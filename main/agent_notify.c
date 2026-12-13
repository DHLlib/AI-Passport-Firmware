// main/agent_notify.c —— Agent 通知服务：Wi-Fi STA + HTTP server + USB 串口命令 + 通知队列。
#include "agent_notify.h"

#include "bsp_battery.h"
#include "demo_radio.h"

#include "cJSON.h"
#include "driver/usb_serial_jtag.h"
#include "esp_app_desc.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/ip4_addr.h"
#include "nvs.h"
#include "nvs_flash.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "agent_notify";

// Firmware version comes from the app descriptor built from CMake PROJECT_VER,
// so the HTTP and serial protocols can never drift apart again.
static const char *firmware_version(void)
{
    const esp_app_desc_t *desc = esp_app_get_description();
    return (desc && desc->version[0]) ? desc->version : "unknown";
}

#define AGENT_NVS_NAMESPACE "passport"
#define AGENT_HTTP_PORT 8080
#define AGENT_QUEUE_DEPTH 8
#define AGENT_SERIAL_LINE 640

#define AGENT_SOURCE_MAX AGENT_NOTIFY_SOURCE_MAX
#define AGENT_SOURCE_SESSIONS 8
#define AGENT_SOURCE_NAME_MAX 24
#define AGENT_SOURCE_TTL_US (20LL * 1000 * 1000)

typedef struct {
    char name[AGENT_SOURCE_NAME_MAX];
    int count;
    int64_t last_seen_us;
    agent_notify_session_t sessions[AGENT_SOURCE_SESSIONS];
} agent_source_t;

static QueueHandle_t s_queue;
static SemaphoreHandle_t s_board_lock;
static agent_notify_board_t s_board;
static agent_source_t s_sources[AGENT_SOURCE_MAX];
static agent_notify_session_t s_merged[AGENT_SOURCE_MAX * AGENT_SOURCE_SESSIONS];

typedef struct {
    char source[AGENT_NOTIFY_SOURCE_NAME_MAX];
    char name[AGENT_NOTIFY_PROJECT_MAX];
    int rank;
} agent_project_rank_t;

static agent_project_rank_t s_projects[AGENT_SOURCE_MAX * AGENT_SOURCE_SESSIONS];
static int s_project_count;
static httpd_handle_t s_httpd;
static esp_netif_t *s_sta_netif;
static esp_event_handler_instance_t s_wifi_handler;
static esp_event_handler_instance_t s_ip_handler;
static TaskHandle_t s_serial_task;
static bool s_started;
static bool s_wifi_initialized;
static bool s_wifi_started;
static bool s_serial_driver_installed;
static volatile bool s_serial_ready;
static volatile bool s_serial_run;
static volatile bool s_wifi_connected;
static char s_ip[16];
static char s_token[80];

static esp_err_t wifi_start(void);
static void wifi_stop(void);
static void serial_stop(void);

static void copy_text(char *dst, size_t dst_size, const char *src)
{
    if (dst_size == 0) return;
    if (!src) src = "";
    snprintf(dst, dst_size, "%s", src);
}

static bool nvs_load_str(const char *key, char *out, size_t out_size)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(AGENT_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err != ESP_OK) return false;

    size_t length = out_size;
    err = nvs_get_str(handle, key, out, &length);
    nvs_close(handle);
    if (err != ESP_OK) {
        out[0] = '\0';
        return false;
    }
    return true;
}

static esp_err_t nvs_save_str(const char *key, const char *value)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(AGENT_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    err = nvs_set_str(handle, key, value);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}

static void load_token(void)
{
    s_token[0] = '\0';
    (void)nvs_load_str("token", s_token, sizeof(s_token));
}

static bool token_ok(httpd_req_t *req)
{
    if (s_token[0] == '\0') return true;
    char header[sizeof(s_token)];
    if (httpd_req_get_hdr_value_str(req, "X-Passport-Token", header, sizeof(header)) != ESP_OK) {
        return false;
    }
    return strcmp(header, s_token) == 0;
}

static agent_notify_status_t parse_status(const char *status)
{
    if (!status) return AGENT_NOTIFY_SUCCESS;
    if (strcmp(status, "error") == 0) return AGENT_NOTIFY_ERROR;
    if (strcmp(status, "info") == 0) return AGENT_NOTIFY_INFO;
    return AGENT_NOTIFY_SUCCESS;
}

static agent_notify_session_state_t parse_session_state(const char *state)
{
    if (!state) return AGENT_SESSION_IDLE;
    if (strcmp(state, "running") == 0) return AGENT_SESSION_RUNNING;
    if (strcmp(state, "done") == 0) return AGENT_SESSION_DONE;
    if (strcmp(state, "error") == 0) return AGENT_SESSION_ERROR;
    return AGENT_SESSION_IDLE;
}

static bool board_equal(const agent_notify_board_t *left, const agent_notify_board_t *right)
{
    if (left->count != right->count) return false;
    for (int i = 0; i < left->count; ++i) {
        if (left->sessions[i].state != right->sessions[i].state ||
            strcmp(left->sessions[i].id, right->sessions[i].id) != 0 ||
            strcmp(left->sessions[i].source, right->sessions[i].source) != 0 ||
            strcmp(left->sessions[i].project, right->sessions[i].project) != 0 ||
            strcmp(left->sessions[i].session, right->sessions[i].session) != 0) {
            return false;
        }
    }
    return true;
}

static int state_rank(agent_notify_session_state_t state)
{
    switch (state) {
    case AGENT_SESSION_RUNNING: return 0;
    case AGENT_SESSION_ERROR: return 1;
    case AGENT_SESSION_DONE: return 2;
    default: return 3;
    }
}

static int project_rank(const char *source, const char *project)
{
    for (int i = 0; i < s_project_count; ++i) {
        if (strcmp(s_projects[i].source, source) == 0 &&
            strcmp(s_projects[i].name, project) == 0) return s_projects[i].rank;
    }
    return 3;
}

static void build_project_ranks(int total)
{
    s_project_count = 0;
    for (int i = 0; i < total; ++i) {
        int slot = -1;
        for (int j = 0; j < s_project_count; ++j) {
            if (strcmp(s_projects[j].source, s_merged[i].source) == 0 &&
                strcmp(s_projects[j].name, s_merged[i].project) == 0) {
                slot = j;
                break;
            }
        }
        if (slot < 0 && s_project_count < (int)(sizeof(s_projects) / sizeof(s_projects[0]))) {
            slot = s_project_count++;
            copy_text(s_projects[slot].source, sizeof(s_projects[slot].source), s_merged[i].source);
            copy_text(s_projects[slot].name, sizeof(s_projects[slot].name), s_merged[i].project);
            s_projects[slot].rank = 3;
        }
        if (slot >= 0) {
            int rank = state_rank(s_merged[i].state);
            if (rank < s_projects[slot].rank) s_projects[slot].rank = rank;
        }
    }
}

static int session_cmp(const agent_notify_session_t *left, const agent_notify_session_t *right)
{
    int left_project = project_rank(left->source, left->project);
    int right_project = project_rank(right->source, right->project);
    if (left_project != right_project) return left_project - right_project;

    int source_cmp = strcmp(left->source, right->source);
    if (source_cmp != 0) return source_cmp;

    int project_cmp = strcmp(left->project, right->project);
    if (project_cmp != 0) return project_cmp;

    int left_state = state_rank(left->state);
    int right_state = state_rank(right->state);
    if (left_state != right_state) return left_state - right_state;

    int session_cmp = strcmp(left->session, right->session);
    if (session_cmp != 0) return session_cmp;

    return strcmp(left->id, right->id);
}

static void rebuild_board_locked(void)
{
    int total = 0;
    for (int source = 0; source < AGENT_SOURCE_MAX; ++source) {
        for (int i = 0; i < s_sources[source].count && total < (int)(sizeof(s_merged) / sizeof(s_merged[0])); ++i) {
            // Idle means "no task to show"; keep it out of the board.
            if (s_sources[source].sessions[i].state == AGENT_SESSION_IDLE) continue;
            s_merged[total] = s_sources[source].sessions[i];
            copy_text(s_merged[total].source, sizeof(s_merged[total].source), s_sources[source].name);
            ++total;
        }
    }

    // Stable order keeps alternating source snapshots from reshuffling the board.
    build_project_ranks(total);
    for (int i = 1; i < total; ++i) {
        agent_notify_session_t key = s_merged[i];
        int j = i - 1;
        while (j >= 0 && session_cmp(&s_merged[j], &key) > 0) {
            s_merged[j + 1] = s_merged[j];
            --j;
        }
        s_merged[j + 1] = key;
    }

    agent_notify_board_t next = { 0 };
    next.count = total > AGENT_NOTIFY_SESSION_MAX ? AGENT_NOTIFY_SESSION_MAX : total;
    for (int i = 0; i < next.count; ++i) {
        next.sessions[i] = s_merged[i];
        switch (next.sessions[i].state) {
        case AGENT_SESSION_RUNNING: next.running++; break;
        case AGENT_SESSION_DONE: next.done++; break;
        case AGENT_SESSION_ERROR: next.error++; break;
        default: next.idle++; break;
        }
    }

    if (!board_equal(&next, &s_board)) {
        next.revision = s_board.revision + 1;
        s_board = next;
    }
}

static void prune_sources_locked(void)
{
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < AGENT_SOURCE_MAX; ++i) {
        if (s_sources[i].last_seen_us == 0) continue;
        if (now - s_sources[i].last_seen_us <= AGENT_SOURCE_TTL_US) continue;
        memset(&s_sources[i], 0, sizeof(s_sources[i]));
    }
}

static agent_source_t *find_source_locked(const char *name)
{
    for (int i = 0; i < AGENT_SOURCE_MAX; ++i) {
        if (s_sources[i].name[0] != '\0' && strcmp(s_sources[i].name, name) == 0) {
            return &s_sources[i];
        }
    }
    return NULL;
}

static agent_source_t *source_slot_locked(const char *name)
{
    agent_source_t *existing = find_source_locked(name);
    if (existing) return existing;
    for (int i = 0; i < AGENT_SOURCE_MAX; ++i) {
        if (s_sources[i].last_seen_us == 0) return &s_sources[i];
    }

    int oldest = 0;
    for (int i = 1; i < AGENT_SOURCE_MAX; ++i) {
        if (s_sources[i].last_seen_us < s_sources[oldest].last_seen_us) oldest = i;
    }
    return &s_sources[oldest];
}

static bool enqueue_notification(const char *title, const char *summary, const char *status)
{
    if (!s_queue) return false;

    agent_notify_event_t event = { 0 };
    copy_text(event.title, sizeof(event.title), title && title[0] ? title : "Agent");
    copy_text(event.summary, sizeof(event.summary), summary ? summary : "");
    event.status = parse_status(status);

    if (xQueueSend(s_queue, &event, 0) == pdTRUE) return true;

    agent_notify_event_t dropped;
    (void)xQueueReceive(s_queue, &dropped, 0);
    return xQueueSend(s_queue, &event, 0) == pdTRUE;
}

static esp_err_t http_reply_json(httpd_req_t *req, const char *status, cJSON *root)
{
    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!body) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"out of memory\"}");
    }
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, body);
    cJSON_free(body);
    return err;
}

static esp_err_t http_reply_error(httpd_req_t *req, const char *status, const char *message)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return ESP_ERR_NO_MEM;
    cJSON_AddBoolToObject(root, "ok", false);
    cJSON_AddStringToObject(root, "error", message ? message : "error");
    return http_reply_json(req, status, root);
}

static esp_err_t http_health(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return ESP_ERR_NO_MEM;
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddStringToObject(root, "device", "AI Passport");
    cJSON_AddStringToObject(root, "firmware", firmware_version());
    cJSON_AddBoolToObject(root, "wifi", s_wifi_connected);
    cJSON_AddStringToObject(root, "ip", s_ip);
    cJSON_AddNumberToObject(root, "uptime_ms", (double)(esp_timer_get_time() / 1000));
    cJSON_AddNumberToObject(root, "reset_reason", (int)esp_reset_reason());
    cJSON_AddNumberToObject(root, "free_heap", (double)esp_get_free_heap_size());
    return http_reply_json(req, "200 OK", root);
}

static esp_err_t http_status(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return ESP_ERR_NO_MEM;
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddBoolToObject(root, "wifi", s_wifi_connected);
    cJSON_AddStringToObject(root, "ip", s_ip);
    cJSON_AddBoolToObject(root, "serial", s_serial_ready);
    cJSON_AddNumberToObject(root, "battery_soc", bsp_battery_soc());
    cJSON_AddNumberToObject(root, "battery_mv", bsp_battery_mv());
    return http_reply_json(req, "200 OK", root);
}

static esp_err_t http_notify(httpd_req_t *req)
{
    if (!token_ok(req)) return http_reply_error(req, "401 Unauthorized", "invalid token");

    char body[2048];
    int received = httpd_req_recv(req, body, sizeof(body) - 1);
    if (received <= 0) return http_reply_error(req, "400 Bad Request", "empty body");
    if (received >= (int)sizeof(body) - 1) return http_reply_error(req, "413 Payload Too Large", "body too large");
    body[received] = '\0';

    cJSON *root = cJSON_Parse(body);
    if (!root) return http_reply_error(req, "400 Bad Request", "invalid json");

    const cJSON *title = cJSON_GetObjectItemCaseSensitive(root, "title");
    const cJSON *summary = cJSON_GetObjectItemCaseSensitive(root, "summary");
    const cJSON *status = cJSON_GetObjectItemCaseSensitive(root, "status");
    bool queued = enqueue_notification(
        cJSON_IsString(title) ? title->valuestring : "Agent",
        cJSON_IsString(summary) ? summary->valuestring : "",
        cJSON_IsString(status) ? status->valuestring : "success");
    cJSON_Delete(root);

    if (!queued) return http_reply_error(req, "503 Service Unavailable", "notification queue full");

    cJSON *reply = cJSON_CreateObject();
    if (!reply) return ESP_ERR_NO_MEM;
    cJSON_AddBoolToObject(reply, "ok", true);
    cJSON_AddBoolToObject(reply, "queued", true);
    return http_reply_json(req, "202 Accepted", reply);
}

static esp_err_t http_sessions(httpd_req_t *req)
{
    if (!token_ok(req)) return http_reply_error(req, "401 Unauthorized", "invalid token");

    char body[2048];
    int received = httpd_req_recv(req, body, sizeof(body) - 1);
    if (received <= 0) return http_reply_error(req, "400 Bad Request", "empty body");
    if (received >= (int)sizeof(body) - 1) return http_reply_error(req, "413 Payload Too Large", "body too large");
    body[received] = '\0';

    cJSON *root = cJSON_Parse(body);
    if (!root) return http_reply_error(req, "400 Bad Request", "invalid json");
    const cJSON *source_item = cJSON_GetObjectItemCaseSensitive(root, "source");
    const cJSON *presence_item = cJSON_GetObjectItemCaseSensitive(root, "presence");
    const char *source_name = cJSON_IsString(source_item) && source_item->valuestring[0]
        ? source_item->valuestring : "Agent";
    char source_buf[AGENT_NOTIFY_SOURCE_NAME_MAX];
    copy_text(source_buf, sizeof(source_buf), source_name);
    source_name = source_buf;

    if (cJSON_IsTrue(presence_item)) {
        if (!s_board_lock) {
            cJSON_Delete(root);
            return http_reply_error(req, "503 Service Unavailable", "board not ready");
        }
        bool tracked = false;
        xSemaphoreTake(s_board_lock, portMAX_DELAY);
        prune_sources_locked();
        agent_source_t *slot = find_source_locked(source_name);
        if (!slot) {
            for (int i = 0; i < AGENT_SOURCE_MAX; ++i) {
                if (s_sources[i].last_seen_us == 0) {
                    slot = &s_sources[i];
                    break;
                }
            }
        }
        if (slot) {
            if (slot->name[0] == '\0') copy_text(slot->name, sizeof(slot->name), source_name);
            slot->last_seen_us = esp_timer_get_time();
            tracked = true;
        }
        xSemaphoreGive(s_board_lock);
        cJSON_Delete(root);

        cJSON *reply = cJSON_CreateObject();
        if (!reply) return ESP_ERR_NO_MEM;
        cJSON_AddBoolToObject(reply, "ok", true);
        cJSON_AddStringToObject(reply, "source", source_name);
        cJSON_AddBoolToObject(reply, "presence", true);
        cJSON_AddBoolToObject(reply, "tracked", tracked);
        if (!tracked) {
            ESP_LOGW(TAG, "presence dropped: all %d source slots are busy", AGENT_SOURCE_MAX);
        }
        return http_reply_json(req, "202 Accepted", reply);
    }

    const cJSON *sessions = cJSON_GetObjectItemCaseSensitive(root, "sessions");
    if (!cJSON_IsArray(sessions)) {
        cJSON_Delete(root);
        return http_reply_error(req, "400 Bad Request", "sessions must be an array");
    }

    agent_source_t incoming = { 0 };
    copy_text(incoming.name, sizeof(incoming.name), source_name);

    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, sessions) {
        if (incoming.count >= AGENT_SOURCE_SESSIONS) break;
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(item, "id");
        const cJSON *project = cJSON_GetObjectItemCaseSensitive(item, "project");
        const cJSON *session = cJSON_GetObjectItemCaseSensitive(item, "session");
        const cJSON *state = cJSON_GetObjectItemCaseSensitive(item, "state");
        if (!cJSON_IsString(project) || !cJSON_IsString(session) ||
            project->valuestring[0] == '\0' || session->valuestring[0] == '\0') {
            continue;
        }
        agent_notify_session_t *dst = &incoming.sessions[incoming.count];
        copy_text(dst->id, sizeof(dst->id), cJSON_IsString(id) ? id->valuestring : "");
        copy_text(dst->project, sizeof(dst->project), project->valuestring);
        copy_text(dst->session, sizeof(dst->session), session->valuestring);
        dst->state = parse_session_state(cJSON_IsString(state) ? state->valuestring : "idle");
        incoming.count++;
    }
    cJSON_Delete(root);

    if (!s_board_lock) return http_reply_error(req, "503 Service Unavailable", "board not ready");
    xSemaphoreTake(s_board_lock, portMAX_DELAY);
    prune_sources_locked();
    agent_source_t *slot = source_slot_locked(incoming.name);
    *slot = incoming;
    slot->last_seen_us = esp_timer_get_time();
    rebuild_board_locked();
    xSemaphoreGive(s_board_lock);

    cJSON *reply = cJSON_CreateObject();
    if (!reply) return ESP_ERR_NO_MEM;
    cJSON_AddBoolToObject(reply, "ok", true);
    cJSON_AddStringToObject(reply, "source", incoming.name);
    cJSON_AddNumberToObject(reply, "count", incoming.count);
    return http_reply_json(req, "202 Accepted", reply);
}

static const httpd_uri_t s_health_uri = {
    .uri = "/api/v1/health",
    .method = HTTP_GET,
    .handler = http_health,
};
static const httpd_uri_t s_status_uri = {
    .uri = "/api/v1/status",
    .method = HTTP_GET,
    .handler = http_status,
};
static const httpd_uri_t s_notify_uri = {
    .uri = "/api/v1/notify",
    .method = HTTP_POST,
    .handler = http_notify,
};
static const httpd_uri_t s_sessions_uri = {
    .uri = "/api/v1/sessions",
    .method = HTTP_POST,
    .handler = http_sessions,
};

static esp_err_t http_start(void)
{
    if (s_httpd) return ESP_OK;

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = AGENT_HTTP_PORT;
    config.max_uri_handlers = 5;
    config.stack_size = 12288;
    config.lru_purge_enable = true;

    esp_err_t err = httpd_start(&s_httpd, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HTTP server start failed: %s", esp_err_to_name(err));
        s_httpd = NULL;
        return err;
    }

    err = httpd_register_uri_handler(s_httpd, &s_health_uri);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_httpd, &s_status_uri);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_httpd, &s_notify_uri);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_httpd, &s_sessions_uri);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HTTP handler registration failed: %s", esp_err_to_name(err));
        httpd_stop(s_httpd);
        s_httpd = NULL;
        return err;
    }

    ESP_LOGI(TAG, "HTTP listening on port %d", AGENT_HTTP_PORT);
    return ESP_OK;
}

static void http_stop(void)
{
    if (!s_httpd) return;
    httpd_stop(s_httpd);
    s_httpd = NULL;
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_START) {
            wifi_config_t config = { 0 };
            if (esp_wifi_get_config(WIFI_IF_STA, &config) == ESP_OK && config.sta.ssid[0] != '\0') {
                esp_wifi_connect();
            }
        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            s_wifi_connected = false;
            s_ip[0] = '\0';
            wifi_config_t config = { 0 };
            if (s_wifi_started && esp_wifi_get_config(WIFI_IF_STA, &config) == ESP_OK &&
                config.sta.ssid[0] != '\0') {
                esp_wifi_connect();
            }
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = (const ip_event_got_ip_t *)data;
        snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&event->ip_info.ip));
        s_wifi_connected = true;
        ESP_LOGI(TAG, "Wi-Fi connected: %s", s_ip);
    }
}

static esp_err_t wifi_start(void)
{
    if (s_wifi_initialized) return ESP_OK;

    esp_err_t err = demo_radio_nvs_prepare();
    if (err != ESP_OK) return err;
    err = demo_radio_network_prepare();
    if (err != ESP_OK) return err;

    esp_netif_config_t netif_config = ESP_NETIF_DEFAULT_WIFI_STA();
    s_sta_netif = esp_netif_new(&netif_config);
    if (!s_sta_netif) return ESP_ERR_NO_MEM;

    err = esp_netif_attach_wifi_station(s_sta_netif);
    if (err == ESP_OK) err = esp_wifi_set_default_wifi_sta_handlers();
    if (err != ESP_OK) goto fail;

    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&init_config);
    if (err != ESP_OK) goto fail;
    s_wifi_initialized = true;

    err = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                              wifi_event_handler, NULL, &s_wifi_handler);
    if (err == ESP_OK) {
        err = esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                  wifi_event_handler, NULL, &s_ip_handler);
    }
    if (err != ESP_OK) goto fail;

    err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err == ESP_OK) err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) goto fail;

    err = esp_wifi_start();
    if (err != ESP_OK) goto fail;
    s_wifi_started = true;

    char ssid[33];
    char password[65];
    if (nvs_load_str("ssid", ssid, sizeof(ssid)) && ssid[0] != '\0') {
        wifi_config_t config = { 0 };
        copy_text((char *)config.sta.ssid, sizeof(config.sta.ssid), ssid);
        if (nvs_load_str("password", password, sizeof(password))) {
            copy_text((char *)config.sta.password, sizeof(config.sta.password), password);
        }
        err = esp_wifi_set_config(WIFI_IF_STA, &config);
        if (err == ESP_OK) err = esp_wifi_connect();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Saved Wi-Fi connect failed: %s", esp_err_to_name(err));
        }
    }

    return ESP_OK;

fail:
    wifi_stop();
    return err;
}

static void wifi_stop(void)
{
    if (s_wifi_started) {
        esp_wifi_stop();
        s_wifi_started = false;
    }
    if (s_wifi_handler) {
        esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, s_wifi_handler);
        s_wifi_handler = NULL;
    }
    if (s_ip_handler) {
        esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, s_ip_handler);
        s_ip_handler = NULL;
    }
    if (s_wifi_initialized) {
        esp_wifi_deinit();
        s_wifi_initialized = false;
    }
    if (s_sta_netif) {
        esp_netif_destroy_default_wifi(s_sta_netif);
        s_sta_netif = NULL;
    }
    s_wifi_connected = false;
    s_ip[0] = '\0';
}

static esp_err_t wifi_apply_credentials(const char *ssid, const char *password)
{
    if (!s_wifi_initialized || !s_wifi_started) return ESP_ERR_INVALID_STATE;

    wifi_config_t config = { 0 };
    copy_text((char *)config.sta.ssid, sizeof(config.sta.ssid), ssid);
    copy_text((char *)config.sta.password, sizeof(config.sta.password), password ? password : "");

    (void)esp_wifi_disconnect();
    s_wifi_connected = false;
    s_ip[0] = '\0';
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &config);
    if (err != ESP_OK) return err;
    return esp_wifi_connect();
}

static bool wait_for_ip(int timeout_ms)
{
    for (int waited = 0; waited < timeout_ms; waited += 100) {
        if (s_wifi_connected) return true;
        if (!s_serial_run) return false;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return s_wifi_connected;
}

static void serial_reply_raw(const char *json)
{
    if (!s_serial_ready) return;
    char line[AGENT_SERIAL_LINE];
    int length = snprintf(line, sizeof(line), "@PASSPORT %s\n", json);
    if (length <= 0) return;
    (void)usb_serial_jtag_write_bytes(line, strlen(line), pdMS_TO_TICKS(100));
}

static void serial_reply(cJSON *root)
{
    char *body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!body) return;
    serial_reply_raw(body);
    cJSON_free(body);
}

static void serial_error(const char *message)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return;
    cJSON_AddBoolToObject(root, "ok", false);
    cJSON_AddStringToObject(root, "error", message ? message : "error");
    serial_reply(root);
}

static void serial_ok(void)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return;
    cJSON_AddBoolToObject(root, "ok", true);
    serial_reply(root);
}

static void serial_handle(const char *json)
{
    cJSON *root = cJSON_Parse(json);
    if (!root) {
        serial_error("invalid json");
        return;
    }

    const cJSON *command = cJSON_GetObjectItemCaseSensitive(root, "cmd");
    if (!cJSON_IsString(command) || !command->valuestring) {
        cJSON_Delete(root);
        serial_error("missing cmd");
        return;
    }
    const char *cmd = command->valuestring;

    if (strcmp(cmd, "ping") == 0) {
        cJSON *reply = cJSON_CreateObject();
        if (reply) {
            cJSON_AddBoolToObject(reply, "ok", true);
            cJSON_AddStringToObject(reply, "device", "AI Passport");
            cJSON_AddStringToObject(reply, "firmware", firmware_version());
            serial_reply(reply);
        }
    } else if (strcmp(cmd, "wifi.status") == 0) {
        cJSON *reply = cJSON_CreateObject();
        if (reply) {
            cJSON_AddBoolToObject(reply, "ok", true);
            cJSON_AddBoolToObject(reply, "connected", s_wifi_connected);
            cJSON_AddStringToObject(reply, "ip", s_ip);
            serial_reply(reply);
        }
    } else if (strcmp(cmd, "wifi.set") == 0) {
        const cJSON *ssid = cJSON_GetObjectItemCaseSensitive(root, "ssid");
        const cJSON *password = cJSON_GetObjectItemCaseSensitive(root, "password");
        if (!cJSON_IsString(ssid) || !ssid->valuestring || ssid->valuestring[0] == '\0' ||
            !cJSON_IsString(password)) {
            cJSON_Delete(root);
            serial_error("ssid and password required");
            return;
        }
        if (strlen(ssid->valuestring) > 32 || strlen(password->valuestring) > 64) {
            cJSON_Delete(root);
            serial_error("credentials too long");
            return;
        }
        esp_err_t err = nvs_save_str("ssid", ssid->valuestring);
        if (err == ESP_OK) err = nvs_save_str("password", password->valuestring);
        if (err == ESP_OK) err = wifi_apply_credentials(ssid->valuestring, password->valuestring);
        if (err != ESP_OK) {
            cJSON_Delete(root);
            serial_error("wifi configure failed");
            return;
        }
        bool connected = wait_for_ip(15000);
        cJSON *reply = cJSON_CreateObject();
        if (reply) {
            cJSON_AddBoolToObject(reply, "ok", connected);
            cJSON_AddStringToObject(reply, "ip", s_ip);
            if (!connected) cJSON_AddStringToObject(reply, "error", "connection timeout");
            serial_reply(reply);
        }
    } else if (strcmp(cmd, "wifi.reset") == 0) {
        nvs_handle_t handle;
        if (nvs_open(AGENT_NVS_NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
            (void)nvs_erase_key(handle, "ssid");
            (void)nvs_erase_key(handle, "password");
            (void)nvs_commit(handle);
            nvs_close(handle);
        }
        wifi_config_t empty = { 0 };
        (void)esp_wifi_disconnect();
        (void)esp_wifi_set_config(WIFI_IF_STA, &empty);
        s_wifi_connected = false;
        s_ip[0] = '\0';
        serial_ok();
    } else if (strcmp(cmd, "config.set") == 0) {
        const cJSON *token = cJSON_GetObjectItemCaseSensitive(root, "token");
        if (!cJSON_IsString(token) || !token->valuestring) {
            cJSON_Delete(root);
            serial_error("token required");
            return;
        }
        esp_err_t err = nvs_save_str("token", token->valuestring);
        if (err != ESP_OK) {
            cJSON_Delete(root);
            serial_error("token save failed");
            return;
        }
        copy_text(s_token, sizeof(s_token), token->valuestring);
        serial_ok();
    } else if (strcmp(cmd, "notify") == 0) {
        const cJSON *title = cJSON_GetObjectItemCaseSensitive(root, "title");
        const cJSON *summary = cJSON_GetObjectItemCaseSensitive(root, "summary");
        const cJSON *status = cJSON_GetObjectItemCaseSensitive(root, "status");
        bool queued = enqueue_notification(
            cJSON_IsString(title) ? title->valuestring : "Agent",
            cJSON_IsString(summary) ? summary->valuestring : "",
            cJSON_IsString(status) ? status->valuestring : "success");
        if (queued) serial_ok();
        else serial_error("queue full");
    } else {
        cJSON_Delete(root);
        serial_error("unknown cmd");
        return;
    }

    cJSON_Delete(root);
}

static void serial_task(void *arg)
{
    (void)arg;
    char line[AGENT_SERIAL_LINE];
    size_t used = 0;
    uint8_t buffer[64];

    while (s_serial_run) {
        int count = usb_serial_jtag_read_bytes(buffer, sizeof(buffer), pdMS_TO_TICKS(100));
        if (count < 0) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        for (int i = 0; i < count; ++i) {
            char ch = (char)buffer[i];
            if (ch == '\n' || ch == '\r') {
                if (used > 0) {
                    line[used] = '\0';
                    if (strncmp(line, "@PASSPORT ", 10) == 0) {
                        serial_handle(line + 10);
                    }
                    used = 0;
                }
            } else if (used < sizeof(line) - 1) {
                line[used++] = ch;
            } else {
                used = 0;
            }
        }
    }

    s_serial_ready = false;
    s_serial_task = NULL;
    vTaskDelete(NULL);
}

static esp_err_t serial_start(void)
{
    if (s_serial_task) return ESP_OK;

    if (!s_serial_driver_installed) {
        usb_serial_jtag_driver_config_t config = {
            .tx_buffer_size = 1024,
            .rx_buffer_size = 1024,
        };
        esp_err_t err = usb_serial_jtag_driver_install(&config);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "USB serial driver unavailable: %s", esp_err_to_name(err));
            return err;
        }
        s_serial_driver_installed = true;
    }

    s_serial_run = true;
    s_serial_ready = true;
    if (xTaskCreate(serial_task, "agent_serial", 4096, NULL, 5, &s_serial_task) != pdPASS) {
        s_serial_run = false;
        s_serial_ready = false;
        s_serial_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static void serial_stop(void)
{
    if (!s_serial_task) {
        s_serial_ready = false;
        return;
    }

    s_serial_run = false;
    for (int i = 0; i < 20 && s_serial_task != NULL; ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (s_serial_task != NULL) {
        vTaskDelete(s_serial_task);
        s_serial_task = NULL;
    }
    s_serial_ready = false;
}

esp_err_t agent_notify_start(void)
{
    if (s_started) return ESP_OK;

    if (!s_queue) {
        s_queue = xQueueCreate(AGENT_QUEUE_DEPTH, sizeof(agent_notify_event_t));
        if (!s_queue) return ESP_ERR_NO_MEM;
    }
    if (!s_board_lock) {
        s_board_lock = xSemaphoreCreateMutex();
        if (!s_board_lock) return ESP_ERR_NO_MEM;
    }

    esp_err_t err = demo_radio_nvs_prepare();
    if (err != ESP_OK) goto fail;

    load_token();

    err = wifi_start();
    if (err != ESP_OK) goto fail;

    err = http_start();
    if (err != ESP_OK) goto fail;

    esp_err_t serial_err = serial_start();
    if (serial_err != ESP_OK) {
        ESP_LOGW(TAG, "Serial setup skipped: %s", esp_err_to_name(serial_err));
    }

    s_started = true;
    ESP_LOGI(TAG, "Agent notify ready: HTTP %d, serial=%d", AGENT_HTTP_PORT, s_serial_ready);
    return ESP_OK;

fail:
    http_stop();
    serial_stop();
    wifi_stop();
    s_started = false;
    return err;
}

void agent_notify_stop(void)
{
    http_stop();
    serial_stop();
    wifi_stop();
    s_started = false;
}

bool agent_notify_pop(agent_notify_event_t *out, TickType_t wait)
{
    if (!out || !s_queue) return false;
    return xQueueReceive(s_queue, out, wait) == pdTRUE;
}

void agent_notify_get_state(agent_notify_state_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->started = s_started;
    out->wifi_connected = s_wifi_connected;
    out->serial_ready = s_serial_ready;
    copy_text(out->ip, sizeof(out->ip), s_ip);
    out->battery_soc = bsp_battery_soc();
    out->battery_mv = bsp_battery_mv();
}

void agent_notify_get_board(agent_notify_board_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!s_board_lock) return;
    xSemaphoreTake(s_board_lock, portMAX_DELAY);
    prune_sources_locked();
    rebuild_board_locked();
    *out = s_board;

    out->source_count = 0;
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < AGENT_SOURCE_MAX; ++i) {
        const agent_source_t *source = &s_sources[i];
        if (source->name[0] == '\0' || source->last_seen_us == 0) continue;
        agent_notify_source_stats_t *stats = &out->sources[out->source_count++];
        memset(stats, 0, sizeof(*stats));
        copy_text(stats->name, sizeof(stats->name), source->name);
        stats->active = now - source->last_seen_us <= AGENT_SOURCE_TTL_US;
        stats->age_ms = now > source->last_seen_us
            ? (uint32_t)((now - source->last_seen_us) / 1000)
            : 0;
        for (int j = 0; j < source->count; ++j) {
            switch (source->sessions[j].state) {
            case AGENT_SESSION_RUNNING: ++stats->running; ++stats->total; break;
            case AGENT_SESSION_DONE: ++stats->done; ++stats->total; break;
            case AGENT_SESSION_ERROR: ++stats->error; ++stats->total; break;
            default: break;
            }
        }
    }
    xSemaphoreGive(s_board_lock);
}
