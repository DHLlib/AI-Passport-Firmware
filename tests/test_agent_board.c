// tests/test_agent_board.c —— agent_board.c 的宿主测试：解析、排序、TTL、槽位与合并。
//
// 这个文件只依赖 C 标准库，校验的是真正的产品逻辑，不是替身实现。
#include "agent_board.h"

#include <stdio.h>
#include <string.h>

static int s_failures;

#define CHECK(cond) do { \
    if (!(cond)) { \
        printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
        ++s_failures; \
    } \
} while (0)

static void fill_session(agent_notify_session_t *session, const char *id, const char *project,
                         const char *label, agent_notify_session_state_t state)
{
    snprintf(session->id, sizeof(session->id), "%s", id);
    snprintf(session->project, sizeof(session->project), "%s", project);
    snprintf(session->session, sizeof(session->session), "%s", label);
    session->source[0] = '\0';
    session->state = state;
}

static void fill_source(agent_source_t *source, const char *name, int64_t last_seen_us)
{
    memset(source, 0, sizeof(*source));
    snprintf(source->name, sizeof(source->name), "%s", name);
    source->last_seen_us = last_seen_us;
}

typedef struct {
    char source[AGENT_NOTIFY_SOURCE_NAME_MAX];
    char name[AGENT_NOTIFY_PROJECT_MAX];
    int rank;
} reference_project_t;

static int reference_project_rank(const reference_project_t *projects, int count,
                                  const char *source, const char *project)
{
    for (int i = 0; i < count; ++i) {
        if (strcmp(projects[i].source, source) == 0 &&
            strcmp(projects[i].name, project) == 0) {
            return projects[i].rank;
        }
    }
    return 3;
}

static int reference_session_cmp(const agent_notify_session_t *left,
                                 const agent_notify_session_t *right,
                                 const reference_project_t *projects, int project_count)
{
    int left_project = reference_project_rank(projects, project_count, left->source, left->project);
    int right_project = reference_project_rank(projects, project_count, right->source, right->project);
    if (left_project != right_project) return left_project - right_project;

    int cmp = strcmp(left->source, right->source);
    if (cmp != 0) return cmp;
    cmp = strcmp(left->project, right->project);
    if (cmp != 0) return cmp;

    int left_state = agent_board_state_rank(left->state);
    int right_state = agent_board_state_rank(right->state);
    if (left_state != right_state) return left_state - right_state;

    cmp = strcmp(left->session, right->session);
    if (cmp != 0) return cmp;
    return strcmp(left->id, right->id);
}

// 旧的整条会话合并 + 每次比较都查项目排名，保留在测试里做顺序参考。
static void reference_rebuild(const agent_source_t *sources, agent_notify_board_t *board)
{
    agent_notify_session_t merged[AGENT_NOTIFY_SOURCE_MAX * AGENT_NOTIFY_SOURCE_SESSIONS];
    reference_project_t projects[AGENT_NOTIFY_SOURCE_MAX * AGENT_NOTIFY_SOURCE_SESSIONS];
    int project_count = 0;
    int total = 0;

    for (int source = 0; source < AGENT_NOTIFY_SOURCE_MAX; ++source) {
        for (int i = 0; i < sources[source].count && i < AGENT_NOTIFY_SOURCE_SESSIONS; ++i) {
            if (total >= (int)(sizeof(merged) / sizeof(merged[0]))) break;
            if (sources[source].sessions[i].state == AGENT_SESSION_IDLE) continue;
            merged[total] = sources[source].sessions[i];
            snprintf(merged[total].source, sizeof(merged[total].source), "%s", sources[source].name);
            ++total;
        }
    }

    for (int i = 0; i < total; ++i) {
        int slot = -1;
        for (int j = 0; j < project_count; ++j) {
            if (strcmp(projects[j].source, merged[i].source) == 0 &&
                strcmp(projects[j].name, merged[i].project) == 0) {
                slot = j;
                break;
            }
        }
        if (slot < 0) {
            slot = project_count++;
            snprintf(projects[slot].source, sizeof(projects[slot].source), "%s", merged[i].source);
            snprintf(projects[slot].name, sizeof(projects[slot].name), "%s", merged[i].project);
            projects[slot].rank = 3;
        }
        int rank = agent_board_state_rank(merged[i].state);
        if (rank < projects[slot].rank) projects[slot].rank = rank;
    }

    for (int i = 1; i < total; ++i) {
        agent_notify_session_t key = merged[i];
        int j = i - 1;
        while (j >= 0 && reference_session_cmp(&merged[j], &key, projects, project_count) > 0) {
            merged[j + 1] = merged[j];
            --j;
        }
        merged[j + 1] = key;
    }

    memset(board, 0, sizeof(*board));
    board->count = total > AGENT_NOTIFY_SESSION_MAX ? AGENT_NOTIFY_SESSION_MAX : total;
    for (int i = 0; i < board->count; ++i) {
        board->sessions[i] = merged[i];
        switch (board->sessions[i].state) {
        case AGENT_SESSION_RUNNING: board->running++; break;
        case AGENT_SESSION_DONE: board->done++; break;
        case AGENT_SESSION_ERROR: board->error++; break;
        default: board->idle++; break;
        }
    }
}

static uint32_t test_random(uint32_t *state)
{
    uint32_t value = *state;
    value ^= value << 13;
    value ^= value >> 17;
    value ^= value << 5;
    *state = value;
    return value;
}

static void test_parse_state(void)
{
    CHECK(agent_board_parse_state("running") == AGENT_SESSION_RUNNING);
    CHECK(agent_board_parse_state("done") == AGENT_SESSION_DONE);
    CHECK(agent_board_parse_state("error") == AGENT_SESSION_ERROR);
    CHECK(agent_board_parse_state("idle") == AGENT_SESSION_IDLE);
    CHECK(agent_board_parse_state("RUNNING") == AGENT_SESSION_IDLE);  // 大小写敏感
    CHECK(agent_board_parse_state("") == AGENT_SESSION_IDLE);
    CHECK(agent_board_parse_state(NULL) == AGENT_SESSION_IDLE);
}

static void test_state_rank(void)
{
    CHECK(agent_board_state_rank(AGENT_SESSION_RUNNING) < agent_board_state_rank(AGENT_SESSION_ERROR));
    CHECK(agent_board_state_rank(AGENT_SESSION_ERROR) < agent_board_state_rank(AGENT_SESSION_DONE));
    CHECK(agent_board_state_rank(AGENT_SESSION_DONE) < agent_board_state_rank(AGENT_SESSION_IDLE));
}

static void test_prune(void)
{
    agent_source_t sources[2];
    const int64_t ttl = 20LL * 1000 * 1000;
    fill_source(&sources[0], "fresh", 1000000);
    fill_source(&sources[1], "stale", 1000000);
    sources[0].count = 1;

    // 刚好等于 TTL 仍算存活；超过一个微秒才清空。
    CHECK(!agent_board_prune(sources, 2, 1000000 + ttl, ttl));
    CHECK(sources[0].name[0] != '\0');
    CHECK(sources[1].name[0] != '\0');

    CHECK(agent_board_prune(sources, 2, 1000000 + ttl + 1, ttl));
    CHECK(sources[0].name[0] == '\0');
    CHECK(sources[1].name[0] == '\0');
    CHECK(sources[0].count == 0);
    CHECK(!agent_board_prune(sources, 2, 1000000 + ttl + 1, ttl));

    // 从未上报的槽位（last_seen_us == 0）不参与淘汰，也不会被“复活”。
    agent_source_t idle[1];
    memset(idle, 0, sizeof(idle));
    CHECK(!agent_board_prune(idle, 1, 999999999LL, ttl));
    CHECK(idle[0].last_seen_us == 0);
    CHECK(!agent_board_prune(NULL, 1, 0, ttl));
}

static void test_find_and_pick(void)
{
    agent_source_t sources[2];
    fill_source(&sources[0], "alpha", 500);
    fill_source(&sources[1], "", 0);  // 空槽

    CHECK(agent_board_find_source(sources, 2, "alpha") == 0);
    CHECK(agent_board_find_source(sources, 2, "beta") == -1);

    // 同名复用已有槽位。
    CHECK(agent_board_pick_slot(sources, 2, "alpha") == 0);
    // 新名字落到空槽。
    CHECK(agent_board_pick_slot(sources, 2, "beta") == 1);

    // 全满时不抢占活跃来源，返回 -1；等 TTL 清掉空槽后才能接纳新来源。
    fill_source(&sources[0], "old", 100);
    fill_source(&sources[1], "new", 900);
    CHECK(agent_board_pick_slot(sources, 2, "third") == -1);
    CHECK(agent_board_find_source(sources, 2, "old") == 0);
    CHECK(agent_board_find_source(sources, 2, "new") == 1);
    CHECK(agent_board_pick_slot(sources, 2, "new") == 1);

    CHECK(agent_board_find_source(sources, 0, "old") == -1);
    CHECK(agent_board_pick_slot(sources, 0, "old") == -1);
}

static void test_rebuild_filters_and_counts(void)
{
    agent_source_t sources[AGENT_NOTIFY_SOURCE_MAX];
    memset(sources, 0, sizeof(sources));
    agent_notify_board_t board;
    memset(&board, 0, sizeof(board));

    fill_source(&sources[0], "DSH", 1000);
    fill_session(&sources[0].sessions[0], "s1", "app", "running task", AGENT_SESSION_RUNNING);
    fill_session(&sources[0].sessions[1], "s2", "app", "idle task", AGENT_SESSION_IDLE);
    fill_session(&sources[0].sessions[2], "s3", "app", "done task", AGENT_SESSION_DONE);
    sources[0].count = 3;

    agent_board_rebuild(sources, AGENT_NOTIFY_SOURCE_MAX, &board);
    CHECK(board.count == 2);          // idle 不上屏
    CHECK(board.running == 1);
    CHECK(board.done == 1);
    CHECK(board.error == 0);
    CHECK(board.revision == 1);       // 内容变化 → 自增
    CHECK(strcmp(board.sessions[0].source, "DSH") == 0);  // source 来自来源名

    // 内容不变时 revision 不应变化（UI 依靠它避免重复重绘）。
    agent_board_rebuild(sources, AGENT_NOTIFY_SOURCE_MAX, &board);
    CHECK(board.revision == 1);

    // 内容变化则自增。
    sources[0].sessions[2].state = AGENT_SESSION_ERROR;
    agent_board_rebuild(sources, AGENT_NOTIFY_SOURCE_MAX, &board);
    CHECK(board.revision == 2);
    CHECK(board.error == 1);
    CHECK(board.done == 0);
}

static void test_rebuild_ordering(void)
{
    agent_source_t sources[AGENT_NOTIFY_SOURCE_MAX];
    memset(sources, 0, sizeof(sources));
    agent_notify_board_t board;
    memset(&board, 0, sizeof(board));

    // 同一项目里，running 排在 done 之前。
    fill_source(&sources[0], "alpha", 1000);
    fill_session(&sources[0].sessions[0], "a-done", "proj", "finished", AGENT_SESSION_DONE);
    fill_session(&sources[0].sessions[1], "a-run", "proj", "working", AGENT_SESSION_RUNNING);
    sources[0].count = 2;

    // 另一个项目整体处于 done，应排在 alpha/proj 之后。
    fill_source(&sources[1], "beta", 1000);
    fill_session(&sources[1].sessions[0], "b-done", "other", "archived", AGENT_SESSION_DONE);
    sources[1].count = 1;

    agent_board_rebuild(sources, AGENT_NOTIFY_SOURCE_MAX, &board);
    CHECK(board.count == 3);
    CHECK(strcmp(board.sessions[0].id, "a-run") == 0);
    CHECK(strcmp(board.sessions[1].id, "a-done") == 0);
    CHECK(strcmp(board.sessions[2].id, "b-done") == 0);
    CHECK(strcmp(board.sessions[2].source, "beta") == 0);
}

static void test_rebuild_truncates_to_board_max(void)
{
    agent_source_t sources[AGENT_NOTIFY_SOURCE_MAX];
    memset(sources, 0, sizeof(sources));
    agent_notify_board_t board;
    memset(&board, 0, sizeof(board));

    // 每个来源都塞满，总数超过看板上限，应只保留 AGENT_NOTIFY_SESSION_MAX 条。
    for (int s = 0; s < AGENT_NOTIFY_SOURCE_MAX; ++s) {
        char name[16];
        snprintf(name, sizeof(name), "src%d", s);
        fill_source(&sources[s], name, 1000);
        for (int i = 0; i < AGENT_NOTIFY_SOURCE_SESSIONS; ++i) {
            char id[16];
            snprintf(id, sizeof(id), "s%d-%d", s, i);
            fill_session(&sources[s].sessions[i], id, "proj", "task", AGENT_SESSION_RUNNING);
        }
        sources[s].count = AGENT_NOTIFY_SOURCE_SESSIONS;
    }

    agent_board_rebuild(sources, AGENT_NOTIFY_SOURCE_MAX, &board);
    CHECK(board.count == AGENT_NOTIFY_SESSION_MAX);
    CHECK(board.running == AGENT_NOTIFY_SESSION_MAX);
    CHECK(board.idle == 0);
}

static void test_rebuild_ignores_out_of_range_count(void)
{
    agent_source_t sources[AGENT_NOTIFY_SOURCE_MAX];
    memset(sources, 0, sizeof(sources));
    agent_notify_board_t board;
    memset(&board, 0, sizeof(board));

    fill_source(&sources[0], "bad", 1000);
    fill_session(&sources[0].sessions[0], "only", "proj", "task", AGENT_SESSION_RUNNING);
    sources[0].count = AGENT_NOTIFY_SOURCE_SESSIONS + 5;  // 非法计数不能越界读

    agent_board_rebuild(sources, AGENT_NOTIFY_SOURCE_MAX, &board);
    CHECK(board.count == 1);
}

static void test_rebuild_ordering_keys(void)
{
    agent_source_t sources[3];
    memset(sources, 0, sizeof(sources));
    agent_notify_board_t board;
    memset(&board, 0, sizeof(board));

    // gamma/p: error -> group rank 1.
    fill_source(&sources[0], "gamma", 1000);
    sources[0].count = 1;
    fill_session(&sources[0].sessions[0], "g1", "p", "x", AGENT_SESSION_ERROR);

    // beta/p: error then running -> the group rank must become 0.
    fill_source(&sources[1], "beta", 1000);
    sources[1].count = 2;
    fill_session(&sources[1].sessions[0], "b2", "p", "b", AGENT_SESSION_ERROR);
    fill_session(&sources[1].sessions[1], "b1", "p", "a", AGENT_SESSION_RUNNING);

    // alpha/q: error -> rank 1. alpha/p and alpha/r: done -> rank 2.
    fill_source(&sources[2], "alpha", 1000);
    sources[2].count = 5;
    fill_session(&sources[2].sessions[0], "a1", "q", "q", AGENT_SESSION_ERROR);
    fill_session(&sources[2].sessions[1], "a3", "p", "x", AGENT_SESSION_DONE);
    fill_session(&sources[2].sessions[2], "a2", "p", "x", AGENT_SESSION_DONE);
    fill_session(&sources[2].sessions[3], "a4", "p", "y", AGENT_SESSION_DONE);
    fill_session(&sources[2].sessions[4], "r1", "r", "x", AGENT_SESSION_DONE);

    agent_board_rebuild(sources, 3, &board);
    CHECK(board.count == 8);
    CHECK(board.running == 1);
    CHECK(board.error == 3);
    CHECK(board.done == 4);
    CHECK(board.idle == 0);

    static const char *expected[] = { "b1", "b2", "a1", "g1", "a2", "a3", "a4", "r1" };
    for (int i = 0; i < (int)(sizeof(expected) / sizeof(expected[0])); ++i) {
        CHECK(strcmp(board.sessions[i].id, expected[i]) == 0);
    }
}

static void test_rebuild_reference_parity(void)
{
    agent_source_t sources[AGENT_NOTIFY_SOURCE_MAX];
    uint32_t rng = 0x13579BDFu;

    for (int seed = 0; seed < 4; ++seed) {
        memset(sources, 0, sizeof(sources));
        for (int source = 0; source < AGENT_NOTIFY_SOURCE_MAX; ++source) {
            char name[AGENT_NOTIFY_SOURCE_NAME_MAX];
            snprintf(name, sizeof(name), "src%d-%d", seed, AGENT_NOTIFY_SOURCE_MAX - source);
            fill_source(&sources[source], name, 1000);
            for (int i = 0; i < AGENT_NOTIFY_SOURCE_SESSIONS; ++i) {
                char id[AGENT_NOTIFY_SESSION_ID_MAX];
                char project[AGENT_NOTIFY_PROJECT_MAX];
                char label[AGENT_NOTIFY_SESSION_LABEL_MAX];
                // Seeds 0 and 1 use 8 distinct projects per source, so the
                // producer sees all 64 project groups and a full 16-row board.
                int project_index = seed < 2 ? i : (int)(test_random(&rng) % 8);
                snprintf(id, sizeof(id), "id-%d-%d-%d", seed, source, i);
                snprintf(project, sizeof(project), "proj%d", project_index);
                snprintf(label, sizeof(label), "task%u", (unsigned)(test_random(&rng) % 4));
                agent_notify_session_state_t state;
                if (seed < 2) {
                    static const agent_notify_session_state_t states[] = {
                        AGENT_SESSION_RUNNING, AGENT_SESSION_ERROR, AGENT_SESSION_DONE,
                    };
                    state = states[test_random(&rng) % 3];
                } else {
                    static const agent_notify_session_state_t states[] = {
                        AGENT_SESSION_RUNNING, AGENT_SESSION_ERROR, AGENT_SESSION_DONE,
                        AGENT_SESSION_IDLE,
                    };
                    state = states[test_random(&rng) % 4];
                }
                fill_session(&sources[source].sessions[i], id, project, label, state);
            }
            sources[source].count = AGENT_NOTIFY_SOURCE_SESSIONS;
        }

        agent_notify_board_t actual;
        agent_notify_board_t expected;
        memset(&actual, 0, sizeof(actual));
        agent_board_rebuild(sources, AGENT_NOTIFY_SOURCE_MAX, &actual);
        reference_rebuild(sources, &expected);

        CHECK(actual.count == expected.count);
        CHECK(actual.running == expected.running);
        CHECK(actual.done == expected.done);
        CHECK(actual.error == expected.error);
        CHECK(actual.idle == expected.idle);
        if (seed < 2) CHECK(actual.count == AGENT_NOTIFY_SESSION_MAX);
        for (int i = 0; i < actual.count; ++i) {
            CHECK(actual.sessions[i].state == expected.sessions[i].state);
            CHECK(strcmp(actual.sessions[i].id, expected.sessions[i].id) == 0);
            CHECK(strcmp(actual.sessions[i].source, expected.sessions[i].source) == 0);
            CHECK(strcmp(actual.sessions[i].project, expected.sessions[i].project) == 0);
            CHECK(strcmp(actual.sessions[i].session, expected.sessions[i].session) == 0);
        }
    }
}

static void test_prune_then_rebuild_removes_sessions(void)
{
    agent_source_t sources[2];
    agent_notify_board_t board;
    memset(sources, 0, sizeof(sources));
    memset(&board, 0, sizeof(board));
    const int64_t ttl = 20LL * 1000 * 1000;

    fill_source(&sources[0], "alpha", 1000);
    sources[0].count = 1;
    fill_session(&sources[0].sessions[0], "s1", "app", "task", AGENT_SESSION_RUNNING);
    fill_source(&sources[1], "beta", 1000);
    sources[1].count = 1;
    fill_session(&sources[1].sessions[0], "s2", "app", "task", AGENT_SESSION_DONE);

    agent_board_rebuild(sources, 2, &board);
    CHECK(board.count == 2);
    const uint32_t revision = board.revision;

    CHECK(agent_board_prune(sources, 2, 1000 + ttl + 1, ttl));
    agent_board_rebuild(sources, 2, &board);
    CHECK(board.count == 0);
    CHECK(board.running == 0);
    CHECK(board.done == 0);
    CHECK(board.revision == revision + 1);
}

static void test_equal_ignores_revision(void)
{
    agent_notify_board_t left;
    agent_notify_board_t right;
    memset(&left, 0, sizeof(left));
    memset(&right, 0, sizeof(right));

    left.revision = 1;
    right.revision = 7;
    CHECK(agent_board_equal(&left, &right));

    left.count = 1;
    CHECK(!agent_board_equal(&left, &right));

    right.count = 1;
    CHECK(agent_board_equal(&left, &right));

    fill_session(&right.sessions[0], "x", "p", "l", AGENT_SESSION_DONE);
    CHECK(!agent_board_equal(&left, &right));
    CHECK(!agent_board_equal(NULL, &right));
}

int main(void)
{
    test_parse_state();
    test_state_rank();
    test_prune();
    test_find_and_pick();
    test_rebuild_filters_and_counts();
    test_rebuild_ordering();
    test_rebuild_truncates_to_board_max();
    test_rebuild_ignores_out_of_range_count();
    test_rebuild_ordering_keys();
    test_rebuild_reference_parity();
    test_prune_then_rebuild_removes_sessions();
    test_equal_ignores_revision();

    if (s_failures) {
        printf("agent_board: %d check(s) failed\n", s_failures);
        return 1;
    }
    printf("agent_board: all checks passed\n");
    return 0;
}
