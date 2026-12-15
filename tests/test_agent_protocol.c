// tests/test_agent_protocol.c —— agent_protocol.c 的宿主测试：
// token 校验边界、fail-closed 状态映射、鉴权分类、串口命令名、设备 ID 与通知队列。
//
// 这个文件只依赖 C 标准库，测试的是固件实际使用的纯逻辑实现。
#include "agent_protocol.h"

#include <stdio.h>
#include <string.h>

static int s_failures;

#define CHECK(cond) do { \
    if (!(cond)) { \
        printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
        ++s_failures; \
    } \
} while (0)

static void test_token_validation(void)
{
    char token[AGENT_TOKEN_STORAGE_SIZE + 1];

    CHECK(agent_token_validate(NULL) == AGENT_TOKEN_EMPTY);
    CHECK(agent_token_validate("") == AGENT_TOKEN_EMPTY);
    CHECK(agent_token_validate("a") == AGENT_TOKEN_VALID);
    CHECK(agent_token_validate("!") == AGENT_TOKEN_VALID);
    CHECK(agent_token_validate("~") == AGENT_TOKEN_VALID);
    CHECK(agent_token_validate("abc-DEF_012.~") == AGENT_TOKEN_VALID);

    memset(token, 'a', AGENT_TOKEN_MAX_LENGTH);
    token[AGENT_TOKEN_MAX_LENGTH] = '\0';
    CHECK(agent_token_validate(token) == AGENT_TOKEN_VALID);

    memset(token, 'a', AGENT_TOKEN_MAX_LENGTH + 1);
    token[AGENT_TOKEN_MAX_LENGTH + 1] = '\0';
    CHECK(agent_token_validate(token) == AGENT_TOKEN_TOO_LONG);

    CHECK(agent_token_validate("abc def") == AGENT_TOKEN_INVALID_CHAR);
    CHECK(agent_token_validate(" abc") == AGENT_TOKEN_INVALID_CHAR);
    CHECK(agent_token_validate("abc ") == AGENT_TOKEN_INVALID_CHAR);
    CHECK(agent_token_validate("abc\tdef") == AGENT_TOKEN_INVALID_CHAR);
    CHECK(agent_token_validate("abc\ndef") == AGENT_TOKEN_INVALID_CHAR);
    CHECK(agent_token_validate("abc\rdef") == AGENT_TOKEN_INVALID_CHAR);
    CHECK(agent_token_validate("abc\x01""def") == AGENT_TOKEN_INVALID_CHAR);
    CHECK(agent_token_validate("abc\x7f""def") == AGENT_TOKEN_INVALID_CHAR);
    CHECK(agent_token_validate("abc\x80""def") == AGENT_TOKEN_INVALID_CHAR);
    CHECK(agent_token_validate("caf\xc3\xa9") == AGENT_TOKEN_INVALID_CHAR);
}

static void test_token_state_mapping(void)
{
    char oversized[AGENT_TOKEN_STORAGE_SIZE + 1];
    memset(oversized, 'a', AGENT_TOKEN_STORAGE_SIZE);
    oversized[AGENT_TOKEN_STORAGE_SIZE] = '\0';

    CHECK(strcmp(agent_token_state_name(AGENT_TOKEN_STATE_NONE), "none") == 0);
    CHECK(strcmp(agent_token_state_name(AGENT_TOKEN_STATE_SET), "set") == 0);
    CHECK(strcmp(agent_token_state_name(AGENT_TOKEN_STATE_ERROR), "error") == 0);

    CHECK(!agent_token_required(AGENT_TOKEN_STATE_NONE));
    CHECK(agent_token_required(AGENT_TOKEN_STATE_SET));
    CHECK(agent_token_required(AGENT_TOKEN_STATE_ERROR));

    CHECK(agent_token_state_from_read(AGENT_TOKEN_READ_NOT_FOUND, NULL) ==
          AGENT_TOKEN_STATE_NONE);
    CHECK(agent_token_state_from_read(AGENT_TOKEN_READ_FOUND, "abc") ==
          AGENT_TOKEN_STATE_SET);
    CHECK(agent_token_state_from_read(AGENT_TOKEN_READ_FOUND, "") ==
          AGENT_TOKEN_STATE_ERROR);
    CHECK(agent_token_state_from_read(AGENT_TOKEN_READ_FOUND, "bad token") ==
          AGENT_TOKEN_STATE_ERROR);
    CHECK(agent_token_state_from_read(AGENT_TOKEN_READ_FOUND, oversized) ==
          AGENT_TOKEN_STATE_ERROR);
    CHECK(agent_token_state_from_read(AGENT_TOKEN_READ_ERROR, "abc") ==
          AGENT_TOKEN_STATE_ERROR);
    CHECK(agent_token_state_from_read(AGENT_TOKEN_READ_ERROR, NULL) ==
          AGENT_TOKEN_STATE_ERROR);
}

static void test_auth_classification(void)
{
    CHECK(agent_auth_http_status(AGENT_AUTH_ALLOW) == 200);
    CHECK(agent_auth_http_status(AGENT_AUTH_REJECT) == 401);
    CHECK(agent_auth_http_status(AGENT_AUTH_UNAVAILABLE) == 503);

    CHECK(agent_token_equal("abc", "abc"));
    CHECK(!agent_token_equal("abc", "abd"));
    CHECK(!agent_token_equal("abc", "abcd"));
    CHECK(!agent_token_equal("abc", ""));
    CHECK(!agent_token_equal(NULL, "abc"));
    CHECK(!agent_token_equal("abc", NULL));

    CHECK(agent_auth_evaluate(AGENT_TOKEN_STATE_NONE, "", NULL) == AGENT_AUTH_ALLOW);
    CHECK(agent_auth_evaluate(AGENT_TOKEN_STATE_NONE, "ignored", "wrong") ==
          AGENT_AUTH_ALLOW);
    CHECK(agent_auth_evaluate(AGENT_TOKEN_STATE_SET, "secret", "secret") ==
          AGENT_AUTH_ALLOW);
    CHECK(agent_auth_evaluate(AGENT_TOKEN_STATE_SET, "secret", "wrong") ==
          AGENT_AUTH_REJECT);
    CHECK(agent_auth_evaluate(AGENT_TOKEN_STATE_SET, "secret", NULL) ==
          AGENT_AUTH_REJECT);
    CHECK(agent_auth_evaluate(AGENT_TOKEN_STATE_SET, "secret", "") ==
          AGENT_AUTH_REJECT);
    CHECK(agent_auth_evaluate(AGENT_TOKEN_STATE_ERROR, "secret", "secret") ==
          AGENT_AUTH_UNAVAILABLE);
    CHECK(agent_auth_evaluate(AGENT_TOKEN_STATE_ERROR, "", NULL) ==
          AGENT_AUTH_UNAVAILABLE);
    CHECK(agent_auth_evaluate(AGENT_TOKEN_STATE_SET, "", NULL) ==
          AGENT_AUTH_UNAVAILABLE);
    CHECK(agent_auth_evaluate(AGENT_TOKEN_STATE_SET, "bad token", "bad token") ==
          AGENT_AUTH_UNAVAILABLE);
}

static void test_serial_command_parsing(void)
{
    CHECK(agent_serial_command_parse("ping") == AGENT_SERIAL_CMD_PING);
    CHECK(agent_serial_command_parse("wifi.status") == AGENT_SERIAL_CMD_WIFI_STATUS);
    CHECK(agent_serial_command_parse("wifi.set") == AGENT_SERIAL_CMD_WIFI_SET);
    CHECK(agent_serial_command_parse("wifi.reset") == AGENT_SERIAL_CMD_WIFI_RESET);
    CHECK(agent_serial_command_parse("config.set") == AGENT_SERIAL_CMD_CONFIG_SET);
    CHECK(agent_serial_command_parse("token.clear") == AGENT_SERIAL_CMD_TOKEN_CLEAR);
    CHECK(agent_serial_command_parse("notify") == AGENT_SERIAL_CMD_NOTIFY);
    CHECK(agent_serial_command_parse("token.clear ") == AGENT_SERIAL_CMD_UNKNOWN);
    CHECK(agent_serial_command_parse("TOKEN.CLEAR") == AGENT_SERIAL_CMD_UNKNOWN);
    CHECK(agent_serial_command_parse("config.clear") == AGENT_SERIAL_CMD_UNKNOWN);
    CHECK(agent_serial_command_parse("") == AGENT_SERIAL_CMD_UNKNOWN);
    CHECK(agent_serial_command_parse(NULL) == AGENT_SERIAL_CMD_UNKNOWN);
}

static void test_mac_formatting(void)
{
    const uint8_t mac[6] = { 0x98, 0xc3, 0x77, 0xf6, 0xdd, 0xa8 };
    const uint8_t zero[6] = { 0 };
    char out[AGENT_DEVICE_ID_SIZE];

    agent_format_mac(mac, out);
    CHECK(strcmp(out, "98:c3:77:f6:dd:a8") == 0);
    CHECK(strlen(out) == AGENT_DEVICE_ID_LENGTH);
    agent_format_mac(zero, out);
    CHECK(strcmp(out, "00:00:00:00:00:00") == 0);
    memset(out, 'x', sizeof(out));
    agent_format_mac(NULL, out);
    CHECK(strcmp(out, "00:00:00:00:00:00") == 0);
}

static agent_notify_event_t make_event(int index)
{
    agent_notify_event_t event = { 0 };
    snprintf(event.title, sizeof(event.title), "event-%d", index);
    snprintf(event.summary, sizeof(event.summary), "summary-%d", index);
    event.status = index % 2 ? AGENT_NOTIFY_ERROR : AGENT_NOTIFY_SUCCESS;
    return event;
}

static void test_notification_queue_full(void)
{
    agent_notify_queue_t queue;
    agent_notify_event_t event;
    agent_notify_event_t out;

    agent_notify_queue_init(&queue);
    CHECK(agent_notify_queue_count(&queue) == 0);
    CHECK(!agent_notify_queue_pop(&queue, &out));

    for (int i = 0; i < AGENT_NOTIFY_QUEUE_DEPTH; ++i) {
        event = make_event(i);
        CHECK(agent_notify_queue_push(&queue, &event) == AGENT_NOTIFY_ENQUEUE_OK);
        CHECK(agent_notify_queue_count(&queue) == i + 1);
    }

    // 第 9 条必须被拒绝，不能淘汰 event-0。
    event = make_event(AGENT_NOTIFY_QUEUE_DEPTH);
    CHECK(agent_notify_queue_push(&queue, &event) == AGENT_NOTIFY_ENQUEUE_FULL);
    CHECK(agent_notify_queue_count(&queue) == AGENT_NOTIFY_QUEUE_DEPTH);

    for (int i = 0; i < AGENT_NOTIFY_QUEUE_DEPTH; ++i) {
        CHECK(agent_notify_queue_pop(&queue, &out));
        char expected[32];
        snprintf(expected, sizeof(expected), "event-%d", i);
        CHECK(strcmp(out.title, expected) == 0);
        CHECK(out.status == (i % 2 ? AGENT_NOTIFY_ERROR : AGENT_NOTIFY_SUCCESS));
    }
    CHECK(!agent_notify_queue_pop(&queue, &out));
    CHECK(agent_notify_queue_count(&queue) == 0);

    // 弹出后空位可以重新使用，队列顺序继续前进。
    event = make_event(42);
    CHECK(agent_notify_queue_push(&queue, &event) == AGENT_NOTIFY_ENQUEUE_OK);
    CHECK(agent_notify_queue_pop(&queue, &out));
    CHECK(strcmp(out.title, "event-42") == 0);
    CHECK(agent_notify_queue_count(&queue) == 0);

    CHECK(agent_notify_queue_push(NULL, &event) == AGENT_NOTIFY_ENQUEUE_FULL);
    CHECK(agent_notify_queue_push(&queue, NULL) == AGENT_NOTIFY_ENQUEUE_FULL);
    CHECK(!agent_notify_queue_pop(NULL, &out));
}

static void test_notify_response_contract(void)
{
    CHECK(strcmp(agent_notify_enqueue_http_status(AGENT_NOTIFY_ENQUEUE_OK),
                 "202 Accepted") == 0);
    CHECK(strcmp(agent_notify_enqueue_http_status(AGENT_NOTIFY_ENQUEUE_FULL),
                 "503 Service Unavailable") == 0);
    CHECK(agent_notify_enqueue_http_error(AGENT_NOTIFY_ENQUEUE_OK) == NULL);
    CHECK(strcmp(agent_notify_enqueue_http_error(AGENT_NOTIFY_ENQUEUE_FULL),
                 "notification queue full") == 0);
    CHECK(agent_notify_enqueue_serial_error(AGENT_NOTIFY_ENQUEUE_OK) == NULL);
    CHECK(strcmp(agent_notify_enqueue_serial_error(AGENT_NOTIFY_ENQUEUE_FULL),
                 "queue full") == 0);
}

int main(void)
{
    test_token_validation();
    test_token_state_mapping();
    test_auth_classification();
    test_serial_command_parsing();
    test_mac_formatting();
    test_notification_queue_full();
    test_notify_response_contract();

    if (s_failures) {
        printf("agent_protocol tests: %d failure(s)\n", s_failures);
        return 1;
    }
    printf("agent_protocol tests: PASS\n");
    return 0;
}
