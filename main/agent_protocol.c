// main/agent_protocol.c —— 纯协议逻辑的实现，只依赖 C 标准库。
#include "agent_protocol.h"

#include <stdio.h>
#include <string.h>

agent_token_validation_t agent_token_validate(const char *token)
{
    if (!token || token[0] == '\0') return AGENT_TOKEN_EMPTY;

    size_t length = strlen(token);
    if (length > AGENT_TOKEN_MAX_LENGTH) return AGENT_TOKEN_TOO_LONG;

    for (size_t i = 0; i < length; ++i) {
        unsigned char ch = (unsigned char)token[i];
        if (ch < 0x21 || ch > 0x7e) return AGENT_TOKEN_INVALID_CHAR;
    }
    return AGENT_TOKEN_VALID;
}

const char *agent_token_state_name(agent_token_state_t state)
{
    switch (state) {
    case AGENT_TOKEN_STATE_SET: return "set";
    case AGENT_TOKEN_STATE_ERROR: return "error";
    case AGENT_TOKEN_STATE_NONE:
    default: return "none";
    }
}

bool agent_token_required(agent_token_state_t state)
{
    return state != AGENT_TOKEN_STATE_NONE;
}

agent_token_state_t agent_token_state_from_read(agent_token_read_result_t read_result,
                                                const char *token)
{
    switch (read_result) {
    case AGENT_TOKEN_READ_NOT_FOUND:
        return AGENT_TOKEN_STATE_NONE;
    case AGENT_TOKEN_READ_FOUND:
        return agent_token_validate(token) == AGENT_TOKEN_VALID
            ? AGENT_TOKEN_STATE_SET
            : AGENT_TOKEN_STATE_ERROR;
    case AGENT_TOKEN_READ_ERROR:
    default:
        return AGENT_TOKEN_STATE_ERROR;
    }
}

bool agent_token_equal(const char *left, const char *right)
{
    if (!left || !right) return false;

    size_t left_length = strlen(left);
    size_t right_length = strlen(right);
    unsigned int difference = (unsigned int)(left_length ^ right_length);
    size_t count = left_length > right_length ? left_length : right_length;

    for (size_t i = 0; i < count; ++i) {
        unsigned char a = i < left_length ? (unsigned char)left[i] : 0;
        unsigned char b = i < right_length ? (unsigned char)right[i] : 0;
        difference |= (unsigned int)(a ^ b);
    }
    return difference == 0;
}

agent_auth_result_t agent_auth_evaluate(agent_token_state_t state, const char *configured,
                                        const char *provided)
{
    if (state == AGENT_TOKEN_STATE_ERROR) return AGENT_AUTH_UNAVAILABLE;
    if (state == AGENT_TOKEN_STATE_NONE) return AGENT_AUTH_ALLOW;
    if (state != AGENT_TOKEN_STATE_SET || agent_token_validate(configured) != AGENT_TOKEN_VALID) {
        return AGENT_AUTH_UNAVAILABLE;
    }
    if (!provided) return AGENT_AUTH_REJECT;
    return agent_token_equal(configured, provided) ? AGENT_AUTH_ALLOW : AGENT_AUTH_REJECT;
}

int agent_auth_http_status(agent_auth_result_t result)
{
    switch (result) {
    case AGENT_AUTH_ALLOW: return 200;
    case AGENT_AUTH_REJECT: return 401;
    case AGENT_AUTH_UNAVAILABLE:
    default: return 503;
    }
}

agent_serial_command_t agent_serial_command_parse(const char *command)
{
    if (!command) return AGENT_SERIAL_CMD_UNKNOWN;
    if (strcmp(command, "ping") == 0) return AGENT_SERIAL_CMD_PING;
    if (strcmp(command, "wifi.status") == 0) return AGENT_SERIAL_CMD_WIFI_STATUS;
    if (strcmp(command, "wifi.set") == 0) return AGENT_SERIAL_CMD_WIFI_SET;
    if (strcmp(command, "wifi.reset") == 0) return AGENT_SERIAL_CMD_WIFI_RESET;
    if (strcmp(command, "config.set") == 0) return AGENT_SERIAL_CMD_CONFIG_SET;
    if (strcmp(command, "token.clear") == 0) return AGENT_SERIAL_CMD_TOKEN_CLEAR;
    if (strcmp(command, "notify") == 0) return AGENT_SERIAL_CMD_NOTIFY;
    return AGENT_SERIAL_CMD_UNKNOWN;
}

void agent_format_mac(const uint8_t mac[6], char out[AGENT_DEVICE_ID_SIZE])
{
    if (!out) return;
    if (!mac) {
        snprintf(out, AGENT_DEVICE_ID_SIZE, "00:00:00:00:00:00");
        return;
    }
    snprintf(out, AGENT_DEVICE_ID_SIZE, "%02x:%02x:%02x:%02x:%02x:%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

void agent_notify_queue_init(agent_notify_queue_t *queue)
{
    if (!queue) return;
    memset(queue, 0, sizeof(*queue));
    queue->head = 0;
    queue->count = 0;
}

agent_notify_enqueue_result_t agent_notify_queue_push(agent_notify_queue_t *queue,
                                                      const agent_notify_event_t *event)
{
    if (!queue || !event || queue->count >= AGENT_NOTIFY_QUEUE_DEPTH) {
        return AGENT_NOTIFY_ENQUEUE_FULL;
    }
    int index = (queue->head + queue->count) % AGENT_NOTIFY_QUEUE_DEPTH;
    queue->events[index] = *event;
    queue->count++;
    return AGENT_NOTIFY_ENQUEUE_OK;
}

bool agent_notify_queue_pop(agent_notify_queue_t *queue, agent_notify_event_t *out)
{
    if (!queue || !out || queue->count <= 0) return false;
    *out = queue->events[queue->head];
    queue->head = (queue->head + 1) % AGENT_NOTIFY_QUEUE_DEPTH;
    queue->count--;
    return true;
}

int agent_notify_queue_count(const agent_notify_queue_t *queue)
{
    return queue ? queue->count : 0;
}

const char *agent_notify_enqueue_http_status(agent_notify_enqueue_result_t result)
{
    return result == AGENT_NOTIFY_ENQUEUE_OK ? "202 Accepted" : "503 Service Unavailable";
}

const char *agent_notify_enqueue_http_error(agent_notify_enqueue_result_t result)
{
    return result == AGENT_NOTIFY_ENQUEUE_OK ? NULL : "notification queue full";
}

const char *agent_notify_enqueue_serial_error(agent_notify_enqueue_result_t result)
{
    return result == AGENT_NOTIFY_ENQUEUE_OK ? NULL : "queue full";
}
