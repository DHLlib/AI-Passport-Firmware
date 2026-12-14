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
    agent_board_prune(sources, 2, 1000000 + ttl, ttl);
    CHECK(sources[0].name[0] != '\0');
    CHECK(sources[1].name[0] != '\0');

    agent_board_prune(sources, 2, 1000000 + ttl + 1, ttl);
    CHECK(sources[0].name[0] == '\0');
    CHECK(sources[1].name[0] == '\0');
    CHECK(sources[0].count == 0);

    // 从未上报的槽位（last_seen_us == 0）不参与淘汰，也不会被“复活”。
    agent_source_t idle[1];
    memset(idle, 0, sizeof(idle));
    agent_board_prune(idle, 1, 999999999LL, ttl);
    CHECK(idle[0].last_seen_us == 0);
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
    test_equal_ignores_revision();

    if (s_failures) {
        printf("agent_board: %d check(s) failed\n", s_failures);
        return 1;
    }
    printf("agent_board: all checks passed\n");
    return 0;
}
