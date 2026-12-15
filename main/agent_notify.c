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
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/ip4_addr.h"
#include "nvs.h"
#include "nvs_flash.h"

#include <stdio.h>
#include <stdlib.h>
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
#define AGENT_SERIAL_LINE 640

#define AGENT_SOURCE_MAX AGENT_NOTIFY_SOURCE_MAX
#define AGENT_SOURCE_SESSIONS AGENT_NOTIFY_SOURCE_SESSIONS
#define AGENT_SOURCE_TTL_US (20LL * 1000 * 1000)

static agent_notify_queue_t *s_queue;
static SemaphoreHandle_t s_queue_lock;
static SemaphoreHandle_t s_queue_ready;
static SemaphoreHandle_t s_board_lock;
static SemaphoreHandle_t s_token_lock;
static agent_notify_board_t s_board;
static agent_source_t s_sources[AGENT_SOURCE_MAX];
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
static char s_token[AGENT_TOKEN_STORAGE_SIZE];
static agent_token_state_t s_token_state = AGENT_TOKEN_STATE_ERROR;
static char s_device_id[AGENT_DEVICE_ID_SIZE] = "00:00:00:00:00:00";

static esp_err_t wifi_start(void);
static void wifi_stop(void);
static void serial_stop(void);

static void copy_text(char *dst, size_t dst_size, const char *src)
{
    if (dst_size == 0) return;
    if (!src) src = "";
    snprintf(dst, dst_size, "%s", src);
}

static esp_err_t nvs_load_str(const char *key, char *out, size_t out_size)
{
    if (!out || out_size == 0) return ESP_ERR_INVALID_ARG;

    nvs_handle_t handle;
    esp_err_t err = nvs_open(AGENT_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err != ESP_OK) return err;

    size_t length = out_size;
    err = nvs_get_str(handle, key, out, &length);
    nvs_close(handle);
    return err;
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

static void token_cache_store(const char *token, agent_token_state_t state)
{
    if (s_token_lock) xSemaphoreTake(s_token_lock, portMAX_DELAY);
    copy_text(s_token, sizeof(s_token),
              state == AGENT_TOKEN_STATE_SET && token ? token : "");
    s_token_state = state;
    if (s_token_lock) xSemaphoreGive(s_token_lock);
}

// 只有 NVS 明确返回 NOT_FOUND 才是“没有 token”；其他错误和内容非法都保持
// fail-closed，保护接口会返回 503，而不是退化成开放访问。
static agent_token_state_t reload_token_cache(void)
{
    char token[AGENT_TOKEN_STORAGE_SIZE] = { 0 };
    agent_token_read_result_t read_result = AGENT_TOKEN_READ_ERROR;
    esp_err_t err = ESP_OK;
    nvs_handle_t handle;

    err = nvs_open(AGENT_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_OK) {
        size_t length = sizeof(token);
        err = nvs_get_str(handle, "token", token, &length);
        nvs_close(handle);
        if (err == ESP_OK) {
            read_result = AGENT_TOKEN_READ_FOUND;
        } else if (err == ESP_ERR_NVS_NOT_FOUND) {
            read_result = AGENT_TOKEN_READ_NOT_FOUND;
        }
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        // READONLY 打开不存在的命名空间也返回 NOT_FOUND；此时 token 键不可能存在。
        read_result = AGENT_TOKEN_READ_NOT_FOUND;
    }
    if (read_result == AGENT_TOKEN_READ_ERROR) {
        ESP_LOGE(TAG, "token storage read failed: %s", esp_err_to_name(err));
    }

    agent_token_state_t state = agent_token_state_from_read(read_result, token);
    token_cache_store(token, state);
    return state;
}

static agent_token_state_t token_state_get(void)
{
    if (!s_token_lock) return AGENT_TOKEN_STATE_ERROR;
    xSemaphoreTake(s_token_lock, portMAX_DELAY);
    agent_token_state_t state = s_token_state;
    xSemaphoreGive(s_token_lock);
    return state;
}

static agent_token_state_t token_snapshot(char *token, size_t token_size)
{
    if (!token || token_size == 0) return AGENT_TOKEN_STATE_ERROR;
    if (!s_token_lock) {
        token[0] = '\0';
        return AGENT_TOKEN_STATE_ERROR;
    }
    xSemaphoreTake(s_token_lock, portMAX_DELAY);
    agent_token_state_t state = s_token_state;
    copy_text(token, token_size, state == AGENT_TOKEN_STATE_SET ? s_token : "");
    xSemaphoreGive(s_token_lock);
    return state;
}

static esp_err_t token_clear_nvs(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(AGENT_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;

    err = nvs_erase_key(handle, "token");
    if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    return err;
}

static agent_auth_result_t request_auth(httpd_req_t *req)
{
    char configured[AGENT_TOKEN_STORAGE_SIZE];
    agent_token_state_t state = token_snapshot(configured, sizeof(configured));
    if (state != AGENT_TOKEN_STATE_SET) {
        return agent_auth_evaluate(state, configured, NULL);
    }

    char header[AGENT_TOKEN_STORAGE_SIZE];
    const char *provided = NULL;
    if (httpd_req_get_hdr_value_str(req, "X-Passport-Token", header, sizeof(header)) == ESP_OK) {
        provided = header;
    }
    return agent_auth_evaluate(state, configured, provided);
}

static agent_notify_status_t parse_status(const char *status)
{
    if (!status) return AGENT_NOTIFY_SUCCESS;
    if (strcmp(status, "error") == 0) return AGENT_NOTIFY_ERROR;
    if (strcmp(status, "info") == 0) return AGENT_NOTIFY_INFO;
    return AGENT_NOTIFY_SUCCESS;
}

static void device_id_init(void)
{
    uint8_t mac[6] = { 0 };
    esp_err_t err = esp_efuse_mac_get_default(mac);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "base MAC read failed: %s", esp_err_to_name(err));
        return;
    }
    agent_format_mac(mac, s_device_id);
}

// health 无鉴权，串口 ping/wifi.status 也不需要 token；它们只暴露状态，
// 不暴露 token 本身。tokenState=error 时 tokenRequired 仍为 true。
static void add_identity_fields(cJSON *root)
{
    agent_token_state_t state = token_state_get();
    cJSON_AddNumberToObject(root, "apiVersion", AGENT_API_VERSION);
    cJSON_AddStringToObject(root, "deviceId", s_device_id);
    cJSON_AddStringToObject(root, "tokenState", agent_token_state_name(state));
    cJSON_AddBoolToObject(root, "tokenRequired", agent_token_required(state));
}

// 下面四个 _locked 包装假定调用方已持有 s_board_lock；纯逻辑本体在 agent_board.c，
// 那样才能在宿主机上跑测试。
static void rebuild_board_locked(void)
{
    agent_board_rebuild(s_sources, AGENT_SOURCE_MAX, &s_board);
}

static void prune_sources_locked(void)
{
    if (agent_board_prune(s_sources, AGENT_SOURCE_MAX, esp_timer_get_time(), AGENT_SOURCE_TTL_US)) {
        // 清理掉来源可能移除可见会话，即使之后没有写入也要重建。
        rebuild_board_locked();
    }
}

static agent_source_t *find_source_locked(const char *name)
{
    int index = agent_board_find_source(s_sources, AGENT_SOURCE_MAX, name);
    return index < 0 ? NULL : &s_sources[index];
}

static agent_source_t *source_slot_locked(const char *name)
{
    int index = agent_board_pick_slot(s_sources, AGENT_SOURCE_MAX, name);
    return index < 0 ? NULL : &s_sources[index];
}

// 外部 HTTP/串口通知的入队路径：队列满时拒绝新通知并保留已有通知，绝不淘汰
// 最旧条目。调用方据此分别返回 503 或 ok:false。
static agent_notify_enqueue_result_t enqueue_external_notification(const char *title,
                                                                   const char *summary,
                                                                   const char *status)
{
    if (!s_queue || !s_queue_lock || !s_queue_ready) return AGENT_NOTIFY_ENQUEUE_FULL;

    agent_notify_event_t event = { 0 };
    copy_text(event.title, sizeof(event.title), title && title[0] ? title : "Agent");
    copy_text(event.summary, sizeof(event.summary), summary ? summary : "");
    event.status = parse_status(status);

    if (xSemaphoreTake(s_queue_lock, portMAX_DELAY) != pdTRUE) {
        return AGENT_NOTIFY_ENQUEUE_FULL;
    }

    agent_notify_enqueue_result_t result = agent_notify_queue_push(s_queue, &event);
    if (result == AGENT_NOTIFY_ENQUEUE_OK) {
        (void)xSemaphoreGive(s_queue_ready);
    }
    xSemaphoreGive(s_queue_lock);
    return result;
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

static esp_err_t http_send_auth_error(httpd_req_t *req, agent_auth_result_t result)
{
    if (result == AGENT_AUTH_UNAVAILABLE) {
        return http_reply_error(req, "503 Service Unavailable", "token storage error");
    }
    return http_reply_error(req, "401 Unauthorized", "invalid token");
}

static esp_err_t http_health(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) return ESP_ERR_NO_MEM;
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddStringToObject(root, "device", "AI Passport");
    cJSON_AddStringToObject(root, "firmware", firmware_version());
    add_identity_fields(root);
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
    agent_auth_result_t auth = request_auth(req);
    if (auth != AGENT_AUTH_ALLOW) return http_send_auth_error(req, auth);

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
    agent_notify_enqueue_result_t queued = enqueue_external_notification(
        cJSON_IsString(title) ? title->valuestring : "Agent",
        cJSON_IsString(summary) ? summary->valuestring : "",
        cJSON_IsString(status) ? status->valuestring : "success");
    cJSON_Delete(root);

    if (queued != AGENT_NOTIFY_ENQUEUE_OK) {
        return http_reply_error(req, agent_notify_enqueue_http_status(queued),
                                 agent_notify_enqueue_http_error(queued));
    }

    cJSON *reply = cJSON_CreateObject();
    if (!reply) return ESP_ERR_NO_MEM;
    cJSON_AddBoolToObject(reply, "ok", true);
    cJSON_AddBoolToObject(reply, "queued", true);
    return http_reply_json(req, agent_notify_enqueue_http_status(queued), reply);
}

static esp_err_t http_sessions(httpd_req_t *req)
{
    agent_auth_result_t auth = request_auth(req);
    if (auth != AGENT_AUTH_ALLOW) return http_send_auth_error(req, auth);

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
        dst->state = agent_board_parse_state(cJSON_IsString(state) ? state->valuestring : "idle");
        incoming.count++;
    }
    cJSON_Delete(root);

    if (!s_board_lock) return http_reply_error(req, "503 Service Unavailable", "board not ready");
    bool tracked = false;
    xSemaphoreTake(s_board_lock, portMAX_DELAY);
    prune_sources_locked();
    agent_source_t *slot = source_slot_locked(incoming.name);
    if (slot) {
        *slot = incoming;
        slot->last_seen_us = esp_timer_get_time();
        rebuild_board_locked();
        tracked = true;
    }
    xSemaphoreGive(s_board_lock);

    cJSON *reply = cJSON_CreateObject();
    if (!reply) return ESP_ERR_NO_MEM;
    cJSON_AddBoolToObject(reply, "ok", true);
    cJSON_AddStringToObject(reply, "source", incoming.name);
    cJSON_AddBoolToObject(reply, "tracked", tracked);
    cJSON_AddNumberToObject(reply, "count", tracked ? incoming.count : 0);
    if (!tracked) {
        cJSON_AddStringToObject(reply, "reason", "source slots full");
        ESP_LOGW(TAG, "sessions dropped: all %d source slots are busy (source=%s)",
                 AGENT_SOURCE_MAX, incoming.name);
    }
    return http_reply_json(req, "202 Accepted", reply);
}

// 只读鉴权检查：用于宿主启动/心跳判断 token 是否有效，不能产生通知等副作用。
static esp_err_t http_auth(httpd_req_t *req)
{
    agent_auth_result_t auth = request_auth(req);
    if (auth != AGENT_AUTH_ALLOW) return http_send_auth_error(req, auth);

    cJSON *reply = cJSON_CreateObject();
    if (!reply) return ESP_ERR_NO_MEM;
    cJSON_AddBoolToObject(reply, "ok", true);
    return http_reply_json(req, "200 OK", reply);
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
static const httpd_uri_t s_auth_uri = {
    .uri = "/api/v1/auth",
    .method = HTTP_GET,
    .handler = http_auth,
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
    if (err == ESP_OK) err = httpd_register_uri_handler(s_httpd, &s_auth_uri);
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

    char ssid[33] = { 0 };
    char password[65] = { 0 };
    if (nvs_load_str("ssid", ssid, sizeof(ssid)) == ESP_OK && ssid[0] != '\0') {
        wifi_config_t config = { 0 };
        copy_text((char *)config.sta.ssid, sizeof(config.sta.ssid), ssid);
        if (nvs_load_str("password", password, sizeof(password)) == ESP_OK) {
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
    agent_serial_command_t command_id = agent_serial_command_parse(command->valuestring);

    if (command_id == AGENT_SERIAL_CMD_PING) {
        cJSON *reply = cJSON_CreateObject();
        if (reply) {
            cJSON_AddBoolToObject(reply, "ok", true);
            cJSON_AddStringToObject(reply, "device", "AI Passport");
            cJSON_AddStringToObject(reply, "firmware", firmware_version());
            add_identity_fields(reply);
            serial_reply(reply);
        }
    } else if (command_id == AGENT_SERIAL_CMD_WIFI_STATUS) {
        cJSON *reply = cJSON_CreateObject();
        if (reply) {
            cJSON_AddBoolToObject(reply, "ok", true);
            cJSON_AddBoolToObject(reply, "connected", s_wifi_connected);
            cJSON_AddStringToObject(reply, "ip", s_ip);
            add_identity_fields(reply);
            serial_reply(reply);
        }
    } else if (command_id == AGENT_SERIAL_CMD_WIFI_SET) {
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
    } else if (command_id == AGENT_SERIAL_CMD_WIFI_RESET) {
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
    } else if (command_id == AGENT_SERIAL_CMD_CONFIG_SET) {
        const cJSON *token = cJSON_GetObjectItemCaseSensitive(root, "token");
        if (!cJSON_IsString(token) || !token->valuestring) {
            cJSON_Delete(root);
            serial_error("token required");
            return;
        }
        agent_token_validation_t validation = agent_token_validate(token->valuestring);
        if (validation == AGENT_TOKEN_EMPTY) {
            cJSON_Delete(root);
            serial_error("token is empty; use token.clear");
            return;
        }
        if (validation != AGENT_TOKEN_VALID) {
            cJSON_Delete(root);
            serial_error("token must be 1-79 visible ASCII bytes");
            return;
        }
        esp_err_t err = nvs_save_str("token", token->valuestring);
        if (err != ESP_OK) {
            cJSON_Delete(root);
            (void)reload_token_cache();
            serial_error("token save failed");
            return;
        }
        token_cache_store(token->valuestring, AGENT_TOKEN_STATE_SET);
        serial_ok();
    } else if (command_id == AGENT_SERIAL_CMD_TOKEN_CLEAR) {
        esp_err_t err = token_clear_nvs();
        if (err != ESP_OK) {
            cJSON_Delete(root);
            (void)reload_token_cache();
            serial_error("token clear failed");
            return;
        }
        token_cache_store(NULL, AGENT_TOKEN_STATE_NONE);
        serial_ok();
    } else if (command_id == AGENT_SERIAL_CMD_NOTIFY) {
        const cJSON *title = cJSON_GetObjectItemCaseSensitive(root, "title");
        const cJSON *summary = cJSON_GetObjectItemCaseSensitive(root, "summary");
        const cJSON *status = cJSON_GetObjectItemCaseSensitive(root, "status");
        agent_notify_enqueue_result_t queued = enqueue_external_notification(
            cJSON_IsString(title) ? title->valuestring : "Agent",
            cJSON_IsString(summary) ? summary->valuestring : "",
            cJSON_IsString(status) ? status->valuestring : "success");
        if (queued == AGENT_NOTIFY_ENQUEUE_OK) serial_ok();
        else serial_error(agent_notify_enqueue_serial_error(queued));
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
        s_queue = calloc(1, sizeof(*s_queue));
        if (!s_queue) return ESP_ERR_NO_MEM;
        agent_notify_queue_init(s_queue);
    }
    if (!s_queue_lock) {
        s_queue_lock = xSemaphoreCreateMutex();
        if (!s_queue_lock) return ESP_ERR_NO_MEM;
    }
    if (!s_queue_ready) {
        s_queue_ready = xSemaphoreCreateCounting(AGENT_NOTIFY_QUEUE_DEPTH, 0);
        if (!s_queue_ready) return ESP_ERR_NO_MEM;
    }
    if (!s_board_lock) {
        s_board_lock = xSemaphoreCreateMutex();
        if (!s_board_lock) return ESP_ERR_NO_MEM;
    }
    if (!s_token_lock) {
        s_token_lock = xSemaphoreCreateMutex();
        if (!s_token_lock) return ESP_ERR_NO_MEM;
    }

    device_id_init();

    esp_err_t err = demo_radio_nvs_prepare();
    if (err != ESP_OK) goto fail;

    (void)reload_token_cache();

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
    if (!out || !s_queue || !s_queue_lock || !s_queue_ready) return false;
    if (xSemaphoreTake(s_queue_ready, wait) != pdTRUE) return false;

    xSemaphoreTake(s_queue_lock, portMAX_DELAY);
    bool popped = agent_notify_queue_pop(s_queue, out);
    xSemaphoreGive(s_queue_lock);
    return popped;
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
    // 写入路径会自己重建；查询路径只有 prune 清理掉来源时才需要重建。
    prune_sources_locked();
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
