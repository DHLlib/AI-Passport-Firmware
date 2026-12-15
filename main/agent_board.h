// main/agent_board.h —— 多来源会话看板的纯逻辑：解析、排序、TTL、合并。
//
// 这一层刻意不包含 ESP-IDF、FreeRTOS、LVGL 头文件，只依赖 C 标准库，
// 因此可以在宿主机上直接编译测试（tests/test_agent_board.c）。
// 传输层（HTTP / 串口）负责收发与加锁，UI 层负责渲染，两者都只读写这里的数据结构。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define AGENT_NOTIFY_TITLE_MAX 64
#define AGENT_NOTIFY_SUMMARY_MAX 384
#define AGENT_NOTIFY_SESSION_MAX 16
#define AGENT_NOTIFY_SOURCE_MAX 8
#define AGENT_NOTIFY_SESSION_ID_MAX 40
#define AGENT_NOTIFY_PROJECT_MAX 48
#define AGENT_NOTIFY_SESSION_LABEL_MAX 48
#define AGENT_NOTIFY_SOURCE_NAME_MAX 24

// 每个来源最多保留的会话数；与看板总数 AGENT_NOTIFY_SESSION_MAX 是两回事。
#define AGENT_NOTIFY_SOURCE_SESSIONS 8

typedef enum {
    AGENT_SESSION_IDLE = 0,
    AGENT_SESSION_RUNNING,
    AGENT_SESSION_DONE,
    AGENT_SESSION_ERROR,
} agent_notify_session_state_t;

typedef struct {
    char id[AGENT_NOTIFY_SESSION_ID_MAX];
    char source[AGENT_NOTIFY_SOURCE_NAME_MAX];
    char project[AGENT_NOTIFY_PROJECT_MAX];
    char session[AGENT_NOTIFY_SESSION_LABEL_MAX];
    agent_notify_session_state_t state;
} agent_notify_session_t;

// 单个来源最近一次推上来的快照。
typedef struct {
    char name[AGENT_NOTIFY_SOURCE_NAME_MAX];
    int count;
    int64_t last_seen_us;
    agent_notify_session_t sessions[AGENT_NOTIFY_SOURCE_SESSIONS];
} agent_source_t;

typedef struct {
    char name[AGENT_NOTIFY_SOURCE_NAME_MAX];
    bool active;
    uint32_t age_ms;
    int total;
    int running;
    int done;
    int error;
} agent_notify_source_stats_t;

typedef struct {
    uint32_t revision;
    int count;
    int running;
    int done;
    int error;
    int idle;
    int source_count;
    agent_notify_source_stats_t sources[AGENT_NOTIFY_SOURCE_MAX];
    agent_notify_session_t sessions[AGENT_NOTIFY_SESSION_MAX];
} agent_notify_board_t;

// "running" / "done" / "error" → 枚举；其余（含 NULL）一律按 idle 处理。
agent_notify_session_state_t agent_board_parse_state(const char *state);

// 上屏优先级：运行中 < 失败 < 完成 < 其他，数值越小越靠前。
int agent_board_state_rank(agent_notify_session_state_t state);

// 两份看板在内容上是否等价（忽略 revision）。
bool agent_board_equal(const agent_notify_board_t *left, const agent_notify_board_t *right);

// 清空超过 ttl_us 未上报的来源；返回是否清理了至少一个来源。
// now_us 由调用方注入，便于测试。
bool agent_board_prune(agent_source_t *sources, int source_max, int64_t now_us, int64_t ttl_us);

// 按名字查找来源，返回下标，未找到返回 -1。
int agent_board_find_source(const agent_source_t *sources, int source_max, const char *name);

// 为 name 选一个槽位：同名优先，其次空槽；满了返回 -1（不抢占活跃来源）。
// 返回下标；source_max 为 0 时返回 -1。
int agent_board_pick_slot(agent_source_t *sources, int source_max, const char *name);

// 把所有来源合并成一块看板：过滤 idle、按项目稳定排序、截断、统计、revision 自增。
// board 既是输入也是输出；只有内容变化时才自增 revision。
void agent_board_rebuild(const agent_source_t *sources, int source_max, agent_notify_board_t *board);
