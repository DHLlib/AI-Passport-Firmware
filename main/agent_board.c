// main/agent_board.c —— 多来源会话看板的纯逻辑实现，可在宿主机上测试。
//
// 这里不调用任何 ESP-IDF API，也不持锁：调用方负责串行化对 sources 的访问。
#include "agent_board.h"

#include <stdio.h>
#include <string.h>

#define AGENT_BOARD_MAX_MERGED (AGENT_NOTIFY_SOURCE_MAX * AGENT_NOTIFY_SOURCE_SESSIONS)

typedef struct {
    char source[AGENT_NOTIFY_SOURCE_NAME_MAX];
    char name[AGENT_NOTIFY_PROJECT_MAX];
    int rank;
} agent_project_rank_t;

// 合并与排序用的静态暂存区。放在 .bss 而不是栈上：最大约 32 条会话，
// 单条超过 150 字节，整块放栈会撑爆 httpd/UI 任务的栈。
static agent_notify_session_t s_merged[AGENT_BOARD_MAX_MERGED];
static agent_project_rank_t s_projects[AGENT_BOARD_MAX_MERGED];
static int s_project_count;

static void board_copy_text(char *dst, size_t dst_size, const char *src)
{
    if (dst_size == 0) return;
    if (!src) src = "";
    snprintf(dst, dst_size, "%s", src);
}

agent_notify_session_state_t agent_board_parse_state(const char *state)
{
    if (!state) return AGENT_SESSION_IDLE;
    if (strcmp(state, "running") == 0) return AGENT_SESSION_RUNNING;
    if (strcmp(state, "done") == 0) return AGENT_SESSION_DONE;
    if (strcmp(state, "error") == 0) return AGENT_SESSION_ERROR;
    return AGENT_SESSION_IDLE;
}

int agent_board_state_rank(agent_notify_session_state_t state)
{
    switch (state) {
    case AGENT_SESSION_RUNNING: return 0;
    case AGENT_SESSION_ERROR: return 1;
    case AGENT_SESSION_DONE: return 2;
    default: return 3;
    }
}

bool agent_board_equal(const agent_notify_board_t *left, const agent_notify_board_t *right)
{
    if (!left || !right) return false;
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

void agent_board_prune(agent_source_t *sources, int source_max, int64_t now_us, int64_t ttl_us)
{
    if (!sources) return;
    for (int i = 0; i < source_max; ++i) {
        if (sources[i].last_seen_us == 0) continue;
        if (now_us - sources[i].last_seen_us <= ttl_us) continue;
        memset(&sources[i], 0, sizeof(sources[i]));
    }
}

int agent_board_find_source(const agent_source_t *sources, int source_max, const char *name)
{
    if (!sources || !name) return -1;
    for (int i = 0; i < source_max; ++i) {
        if (sources[i].name[0] != '\0' && strcmp(sources[i].name, name) == 0) return i;
    }
    return -1;
}

int agent_board_pick_slot(agent_source_t *sources, int source_max, const char *name)
{
    if (!sources || source_max <= 0) return -1;

    int existing = agent_board_find_source(sources, source_max, name);
    if (existing >= 0) return existing;

    for (int i = 0; i < source_max; ++i) {
        if (sources[i].last_seen_us == 0) return i;
    }

    int oldest = 0;
    for (int i = 1; i < source_max; ++i) {
        if (sources[i].last_seen_us < sources[oldest].last_seen_us) oldest = i;
    }
    return oldest;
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
        if (slot < 0 && s_project_count < AGENT_BOARD_MAX_MERGED) {
            slot = s_project_count++;
            board_copy_text(s_projects[slot].source, sizeof(s_projects[slot].source), s_merged[i].source);
            board_copy_text(s_projects[slot].name, sizeof(s_projects[slot].name), s_merged[i].project);
            s_projects[slot].rank = 3;
        }
        if (slot >= 0) {
            int rank = agent_board_state_rank(s_merged[i].state);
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

    int left_state = agent_board_state_rank(left->state);
    int right_state = agent_board_state_rank(right->state);
    if (left_state != right_state) return left_state - right_state;

    int session_cmp = strcmp(left->session, right->session);
    if (session_cmp != 0) return session_cmp;

    return strcmp(left->id, right->id);
}

void agent_board_rebuild(const agent_source_t *sources, int source_max, agent_notify_board_t *board)
{
    if (!sources || !board) return;

    int total = 0;
    for (int source = 0; source < source_max; ++source) {
        for (int i = 0; i < sources[source].count && i < AGENT_NOTIFY_SOURCE_SESSIONS; ++i) {
            if (total >= AGENT_BOARD_MAX_MERGED) break;
            // Idle 表示“没有任务可展示”，不上屏。
            if (sources[source].sessions[i].state == AGENT_SESSION_IDLE) continue;
            s_merged[total] = sources[source].sessions[i];
            board_copy_text(s_merged[total].source, sizeof(s_merged[total].source), sources[source].name);
            ++total;
        }
    }

    // 稳定的项目顺序，避免来源快照交替到达时看板来回跳。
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

    if (!agent_board_equal(&next, board)) {
        next.revision = board->revision + 1;
        *board = next;
    }
}
