// main/agent_notify.h —— Agent 通知服务：Wi-Fi STA + HTTP + USB 串口 + 通知队列。
#pragma once

#include "esp_err.h"
#include "freertos/FreeRTOS.h"

// 看板的数据结构与纯逻辑在 agent_board.h 里，那一层不依赖 ESP-IDF，可宿主测试。
#include "agent_board.h"

#include <stdbool.h>
#include <stdint.h>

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

typedef struct {
    bool started;
    bool wifi_connected;
    bool serial_ready;
    char ip[16];
    int battery_soc;
    int battery_mv;
} agent_notify_state_t;

// 启动 Wi-Fi STA、HTTP 服务和 USB 串口命令解析。可从 app 任务调用；成功后可重复调用。
esp_err_t agent_notify_start(void);

// 停止 HTTP、Wi-Fi 和串口任务，释放本次启动的资源。
void agent_notify_stop(void);

// 取出下一条通知；wait 为 0 时非阻塞。返回 false 表示队列为空。
bool agent_notify_pop(agent_notify_event_t *out, TickType_t wait);

// 拷贝当前状态，供 UI 查询。
void agent_notify_get_state(agent_notify_state_t *out);

// 拷贝最近一次会话看板快照，供 UI 查询。
void agent_notify_get_board(agent_notify_board_t *out);
