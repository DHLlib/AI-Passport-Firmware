// main/agent_board.c —— 多来源会话看板的纯逻辑实现，可在宿主机上测试。
//
// 这里不调用任何 ESP-IDF API，也不持锁：调用方负责串行化对 sources 的访问。
#include "agent_board.h"

#include <string.h>

#define AGENT_BOARD_MAX_MERGED (AGENT_NOTIFY_SOURCE_MAX * AGENT_NOTIFY_SOURCE_SESSIONS)

// 重建与排序用的静态暂存区。调用方保证同一时刻只有一次 rebuild，
// 因此用紧凑候选代替整条会话副本，避免每次重建都复制 64 × 164 字节。
typedef struct {
    uint8_t source;
    uint8_t session;
    uint8_t group;
    uint8_t rank;
} board_candidate_t;

typedef struct {
    const char *source;
    const char *project;
    uint8_t rank;
} board_group_t;

static board_candidate_t s_candidates[AGENT_BOARD_MAX_MERGED];
static board_group_t s_groups[AGENT_BOARD_MAX_MERGED];
static int s_group_count;

_Static_assert(AGENT_BOARD_MAX_MERGED <= UINT8_MAX, "candidate and group indices must fit in uint8_t");

static void board_copy_text(char *dst, size_t dst_size, const char *src)
{
    if (dst_size == 0) return;
    if (!src) src = "";
    size_t length = 0;
    while (length + 1 < dst_size && src[length] != '\0') {
        ++length;
    }
    memcpy(dst, src, length);
    dst[length] = '\0';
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

bool agent_board_prune(agent_source_t *sources, int source_max, int64_t now_us, int64_t ttl_us)
{
    if (!sources) return false;
    bool changed = false;
    for (int i = 0; i < source_max; ++i) {
        if (sources[i].last_seen_us == 0) continue;
        if (now_us - sources[i].last_seen_us <= ttl_us) continue;
        memset(&sources[i], 0, sizeof(sources[i]));
        changed = true;
    }
    return changed;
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
    // 满载时不淘汰任何活跃来源；由调用方拒绝新来源，等 TTL 回收空槽。
    return -1;
}

static const agent_notify_session_t *candidate_session(const agent_source_t *sources,
                                                       const board_candidate_t *candidate)
{
    return &sources[candidate->source].sessions[candidate->session];
}

static void build_project_ranks(const agent_source_t *sources, int total)
{
    s_group_count = 0;
    for (int i = 0; i < total; ++i) {
        board_candidate_t *candidate = &s_candidates[i];
        const agent_notify_session_t *session = candidate_session(sources, candidate);
        const char *source_name = sources[candidate->source].name;
        int slot = -1;
        for (int j = 0; j < s_group_count; ++j) {
            if (strcmp(s_groups[j].source, source_name) == 0 &&
                strcmp(s_groups[j].project, session->project) == 0) {
                slot = j;
                break;
            }
        }
        int rank = agent_board_state_rank(session->state);
        if (slot < 0) {
            slot = s_group_count++;
            s_groups[slot].source = source_name;
            s_groups[slot].project = session->project;
            s_groups[slot].rank = (uint8_t)rank;
        } else if (rank < s_groups[slot].rank) {
            s_groups[slot].rank = (uint8_t)rank;
        }
        candidate->group = (uint8_t)slot;
    }
    for (int i = 0; i < total; ++i) {
        s_candidates[i].rank = s_groups[s_candidates[i].group].rank;
    }
}

static int candidate_cmp(const agent_source_t *sources, const board_candidate_t *left,
                         const board_candidate_t *right)
{
    if (left->rank != right->rank) return (int)left->rank - (int)right->rank;

    const char *left_source = sources[left->source].name;
    const char *right_source = sources[right->source].name;
    int cmp = strcmp(left_source, right_source);
    if (cmp != 0) return cmp;

    const agent_notify_session_t *left_session = candidate_session(sources, left);
    const agent_notify_session_t *right_session = candidate_session(sources, right);
    cmp = strcmp(left_session->project, right_session->project);
    if (cmp != 0) return cmp;

    int left_state = agent_board_state_rank(left_session->state);
    int right_state = agent_board_state_rank(right_session->state);
    if (left_state != right_state) return left_state - right_state;

    cmp = strcmp(left_session->session, right_session->session);
    if (cmp != 0) return cmp;

    return strcmp(left_session->id, right_session->id);
}

static void sort_candidates(const agent_source_t *sources, int total)
{
    for (int i = 1; i < total; ++i) {
        board_candidate_t key = s_candidates[i];
        int j = i - 1;
        while (j >= 0 && candidate_cmp(sources, &s_candidates[j], &key) > 0) {
            s_candidates[j + 1] = s_candidates[j];
            --j;
        }
        s_candidates[j + 1] = key;
    }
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
            s_candidates[total].source = (uint8_t)source;
            s_candidates[total].session = (uint8_t)i;
            ++total;
        }
    }

    // 稳定的项目顺序，避免来源快照交替到达时看板来回跳。
    build_project_ranks(sources, total);
    sort_candidates(sources, total);

    agent_notify_board_t next = { 0 };
    next.count = total > AGENT_NOTIFY_SESSION_MAX ? AGENT_NOTIFY_SESSION_MAX : total;
    for (int i = 0; i < next.count; ++i) {
        const board_candidate_t *candidate = &s_candidates[i];
        const agent_source_t *source = &sources[candidate->source];
        next.sessions[i] = source->sessions[candidate->session];
        board_copy_text(next.sessions[i].source, sizeof(next.sessions[i].source), source->name);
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
