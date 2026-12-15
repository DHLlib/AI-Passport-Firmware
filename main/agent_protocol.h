// main/agent_protocol.h —— Agent Notice 固件的纯协议逻辑：token 状态、鉴权分类、
// 串口命令名、设备 ID 格式化与通知队列。
//
// 这一层不依赖 ESP-IDF、FreeRTOS 或 cJSON，因此可以在宿主机上直接编译测试
// （tests/test_agent_protocol.c）。传输层只负责 IO、锁和响应编码。
#pragma once

#include "agent_board.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// 客户端用这个字段区分旧固件（字段缺失）和 0.4.6+ 的能力。
#define AGENT_API_VERSION 2

// 与 s_token[80] 对应：最多 79 个可见 ASCII 字节加上结尾 NUL。
#define AGENT_TOKEN_MAX_LENGTH 79
#define AGENT_TOKEN_STORAGE_SIZE (AGENT_TOKEN_MAX_LENGTH + 1)

// 设备 ID 是 6 字节 MAC 的小写冒号分隔形式，固定 17 个字符加 NUL。
#define AGENT_DEVICE_ID_LENGTH 17
#define AGENT_DEVICE_ID_SIZE (AGENT_DEVICE_ID_LENGTH + 1)

#define AGENT_NOTIFY_QUEUE_DEPTH 8

typedef enum {
    AGENT_NOTIFY_INFO = 0,
    AGENT_NOTIFY_SUCCESS,
    AGENT_NOTIFY_ERROR,
} agent_notify_status_t;

typedef struct {
    char title[AGENT_NOTIFY_TITLE_MAX];
    char summary[AGENT_NOTIFY_SUMMARY_MAX];
    agent_notify_status_t status;
} agent_notify_event_t;

typedef enum {
    AGENT_TOKEN_STATE_NONE = 0,
    AGENT_TOKEN_STATE_SET,
    AGENT_TOKEN_STATE_ERROR,
} agent_token_state_t;

typedef enum {
    AGENT_TOKEN_READ_FOUND = 0,
    AGENT_TOKEN_READ_NOT_FOUND,
    AGENT_TOKEN_READ_ERROR,
} agent_token_read_result_t;

typedef enum {
    AGENT_TOKEN_VALID = 0,
    AGENT_TOKEN_EMPTY,
    AGENT_TOKEN_TOO_LONG,
    AGENT_TOKEN_INVALID_CHAR,
} agent_token_validation_t;

typedef enum {
    AGENT_AUTH_ALLOW = 0,
    AGENT_AUTH_REJECT,
    AGENT_AUTH_UNAVAILABLE,
} agent_auth_result_t;

typedef enum {
    AGENT_SERIAL_CMD_UNKNOWN = 0,
    AGENT_SERIAL_CMD_PING,
    AGENT_SERIAL_CMD_WIFI_STATUS,
    AGENT_SERIAL_CMD_WIFI_SET,
    AGENT_SERIAL_CMD_WIFI_RESET,
    AGENT_SERIAL_CMD_CONFIG_SET,
    AGENT_SERIAL_CMD_TOKEN_CLEAR,
    AGENT_SERIAL_CMD_NOTIFY,
} agent_serial_command_t;

typedef enum {
    AGENT_NOTIFY_ENQUEUE_OK = 0,
    AGENT_NOTIFY_ENQUEUE_FULL,
} agent_notify_enqueue_result_t;

// 固定容量的外部通知队列；满时拒绝新通知，绝不淘汰已有条目。
typedef struct {
    agent_notify_event_t events[AGENT_NOTIFY_QUEUE_DEPTH];
    int head;
    int count;
} agent_notify_queue_t;

// token 必须是 1-79 字节的可见 ASCII（0x21-0x7E）；NULL 按空值处理。
agent_token_validation_t agent_token_validate(const char *token);

// 对外 token 状态字符串：none / set / error。
const char *agent_token_state_name(agent_token_state_t state);

// 只有 none 允许免 token 访问；set 与 error 都需要 token（error 时接口返回 503）。
bool agent_token_required(agent_token_state_t state);

// 把 NVS 读取结果映射为 fail-closed 的 token 状态。只有 NOT_FOUND 才是 none；
// FOUND 但内容非法，以及任何读取错误，都算 error。
agent_token_state_t agent_token_state_from_read(agent_token_read_result_t read_result,
                                                const char *token);

// 定长时间比较，避免按字节提前返回泄露 token 长度/前缀信息。
bool agent_token_equal(const char *left, const char *right);

// 仅用 token 状态、已存 token 和请求提供的 token 决定鉴权结果，不产生副作用。
agent_auth_result_t agent_auth_evaluate(agent_token_state_t state, const char *configured,
                                        const char *provided);

// 鉴权结果对应的 HTTP 状态码：200 / 401 / 503。
int agent_auth_http_status(agent_auth_result_t result);

// 串口命令名到处理器分支的映射；大小写敏感。
agent_serial_command_t agent_serial_command_parse(const char *command);

// 把 6 字节 MAC 写成小写、冒号分隔的 17 字符字符串；out 至少 18 字节。
void agent_format_mac(const uint8_t mac[6], char out[AGENT_DEVICE_ID_SIZE]);

void agent_notify_queue_init(agent_notify_queue_t *queue);
agent_notify_enqueue_result_t agent_notify_queue_push(agent_notify_queue_t *queue,
                                                      const agent_notify_event_t *event);
bool agent_notify_queue_pop(agent_notify_queue_t *queue, agent_notify_event_t *out);
int agent_notify_queue_count(const agent_notify_queue_t *queue);

// 外部通知入队结果对应的响应契约：HTTP 202/503 与串口错误文本。
const char *agent_notify_enqueue_http_status(agent_notify_enqueue_result_t result);
const char *agent_notify_enqueue_http_error(agent_notify_enqueue_result_t result);
const char *agent_notify_enqueue_serial_error(agent_notify_enqueue_result_t result);
