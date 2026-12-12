// main/demo_agent_notify.c —— Agent Link 会话看板：按项目分组显示运行/完成状态。
#include "demo.h"

#include "agent_notify.h"
#include "agent_sfx.h"
#include "bsp_display.h"

#include "esp_log.h"
#include "lvgl.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "demo_agent";

LV_FONT_DECLARE(app_font_14_cjk);
LV_FONT_DECLARE(app_font_16_cjk);
LV_FONT_DECLARE(app_font_20_cjk);

#define COLOR_BG 0x08131A
#define COLOR_PANEL 0x102732
#define COLOR_INK 0xE5F4F2
#define COLOR_MUTED 0x8FB3B8
#define COLOR_TEAL 0x5EEAD4
#define COLOR_GREEN 0x4ADE80
#define COLOR_ORANGE 0xF59E0B
#define COLOR_RED 0xFB7185
#define COLOR_GREY 0x6F939A
#define BOARD_WIDTH 240
#define BOARD_HEIGHT 232

static lv_obj_t *s_scr;
static lv_obj_t *s_board;
static lv_obj_t *s_counts;
static lv_obj_t *s_toast;
static lv_timer_t *s_timer;
static uint32_t s_board_rev = UINT32_MAX;
static uint32_t s_toast_until;
static agent_notify_board_t s_prev_board;
static bool s_prev_valid;

static lv_obj_t *label(lv_obj_t *parent, int x, int y, const char *text, uint32_t color, const lv_font_t *font)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_set_pos(obj, x, y);
    lv_label_set_text(obj, text);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_text_font(obj, font, 0);
    return obj;
}

static lv_obj_t *dot(lv_obj_t *parent, int x, int y, uint32_t color)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, 8, 8);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_radius(obj, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_set_scrollbar_mode(obj, LV_SCROLLBAR_MODE_OFF);
    return obj;
}

static void clear_children(lv_obj_t *obj)
{
    while (lv_obj_get_child_count(obj) > 0) {
        lv_obj_delete(lv_obj_get_child(obj, 0));
    }
}

static void build_screen(void)
{
    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_scr, 0, 0);

    label(s_scr, 16, 12, "AGENT", COLOR_TEAL, &app_font_20_cjk);

    s_counts = label(s_scr, 0, 16, "0 运行", COLOR_MUTED, &app_font_14_cjk);
    lv_obj_set_width(s_counts, 110);
    lv_obj_set_style_text_align(s_counts, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_align(s_counts, LV_ALIGN_TOP_RIGHT, -16, 16);

    s_board = lv_obj_create(s_scr);
    lv_obj_set_pos(s_board, 0, 40);
    lv_obj_set_size(s_board, BOARD_WIDTH, BOARD_HEIGHT);
    lv_obj_set_style_bg_opa(s_board, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_board, 0, 0);
    lv_obj_set_style_pad_all(s_board, 0, 0);
    lv_obj_set_scrollbar_mode(s_board, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_scroll_dir(s_board, LV_DIR_VER);

    label(s_scr, 12, 286, "OK 刷新", COLOR_MUTED, &app_font_14_cjk);
    label(s_scr, 92, 286, "上下滚动", COLOR_MUTED, &app_font_14_cjk);
    label(s_scr, 170, 286, "长按菜单", COLOR_MUTED, &app_font_14_cjk);

    lv_screen_load(s_scr);
}

static uint32_t session_color(agent_notify_session_state_t state)
{
    if (state == AGENT_SESSION_ERROR) return COLOR_RED;
    if (state == AGENT_SESSION_RUNNING) return COLOR_ORANGE;
    if (state == AGENT_SESSION_DONE) return COLOR_GREEN;
    return COLOR_GREY;
}

static const char *session_text(agent_notify_session_state_t state)
{
    if (state == AGENT_SESSION_ERROR) return "失败";
    if (state == AGENT_SESSION_RUNNING) return "运行";
    if (state == AGENT_SESSION_DONE) return "完成";
    return "空闲";
}

static int board_cue(const agent_notify_board_t *before, const agent_notify_board_t *after)
{
    int cue = 0;
    for (int i = 0; i < after->count; ++i) {
        agent_notify_session_state_t old_state = AGENT_SESSION_IDLE;
        for (int j = 0; j < before->count; ++j) {
            if (strcmp(before->sessions[j].id, after->sessions[i].id) == 0) {
                old_state = before->sessions[j].state;
                break;
            }
        }
        if (old_state == after->sessions[i].state) continue;
        if (after->sessions[i].state == AGENT_SESSION_ERROR) return AGENT_SFX_ERROR;
        if (after->sessions[i].state == AGENT_SESSION_DONE) cue = AGENT_SFX_DONE;
        else if (after->sessions[i].state == AGENT_SESSION_RUNNING && cue == 0) cue = AGENT_SFX_RUNNING;
    }
    return cue;
}

static void rebuild_board(const agent_notify_board_t *board)
{
    if (s_prev_valid) {
        int cue = board_cue(&s_prev_board, board);
        if (cue != 0) agent_sfx_play((agent_sfx_t)cue);
    }
    s_prev_board = *board;
    s_prev_valid = true;

    clear_children(s_board);

    char count_text[32];
    snprintf(count_text, sizeof(count_text), "%d 运行", board->running);
    lv_label_set_text(s_counts, count_text);
    lv_obj_set_style_text_color(s_counts,
                                lv_color_hex(board->running > 0 ? COLOR_ORANGE : COLOR_MUTED), 0);

    if (board->count == 0) {
        lv_obj_t *empty = label(s_board, 0, 0, "暂无会话", COLOR_MUTED, &app_font_14_cjk);
        lv_obj_center(empty);
        return;
    }

    int y = 2;
    char source[AGENT_NOTIFY_SOURCE_NAME_MAX] = "";
    char project[AGENT_NOTIFY_PROJECT_MAX] = "";

    for (int i = 0; i < board->count; ++i) {
        const agent_notify_session_t *session = &board->sessions[i];
        const char *agent = session->source[0] ? session->source : "Agent";
        if (strcmp(source, agent) != 0 || strcmp(project, session->project) != 0) {
            if (i > 0) y += 8;
            lv_obj_t *band = lv_obj_create(s_board);
            lv_obj_set_pos(band, 8, y - 2);
            lv_obj_set_size(band, 224, 24);
            lv_obj_set_style_bg_color(band, lv_color_hex(COLOR_PANEL), 0);
            lv_obj_set_style_bg_opa(band, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(band, 0, 0);
            lv_obj_set_style_radius(band, 6, 0);
            lv_obj_set_style_pad_all(band, 0, 0);
            lv_obj_set_scrollbar_mode(band, LV_SCROLLBAR_MODE_OFF);
            lv_obj_clear_flag(band, LV_OBJ_FLAG_SCROLLABLE);

            char group[AGENT_NOTIFY_SOURCE_NAME_MAX + AGENT_NOTIFY_PROJECT_MAX + 2];
            snprintf(group, sizeof(group), "%s/%s", agent, session->project);
            lv_obj_t *group_label = label(s_board, 16, y + 3, group, COLOR_TEAL, &app_font_14_cjk);
            lv_obj_set_width(group_label, 208);
            lv_label_set_long_mode(group_label, LV_LABEL_LONG_DOT);
            snprintf(source, sizeof(source), "%s", agent);
            snprintf(project, sizeof(project), "%s", session->project);
            y += 24;
        }

        uint32_t color = session_color(session->state);
        dot(s_board, 14, y + 6, color);

        lv_obj_t *name = label(s_board, 26, y, session->session, COLOR_INK, &app_font_14_cjk);
        lv_obj_set_width(name, 174);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);

        lv_obj_t *status = label(s_board, 204, y, session_text(session->state), color, &app_font_14_cjk);
        lv_obj_set_width(status, 28);
        lv_obj_set_style_text_align(status, LV_TEXT_ALIGN_RIGHT, 0);

        y += 22;
    }
}

static void refresh_board(void)
{
    agent_notify_board_t board;
    agent_notify_get_board(&board);
    if (board.revision == s_board_rev) return;
    s_board_rev = board.revision;
    rebuild_board(&board);
}

static void show_toast(const agent_notify_event_t *event)
{
    agent_sfx_play(AGENT_SFX_NOTIFY);
    if (s_toast) {
        lv_obj_delete(s_toast);
        s_toast = NULL;
    }

    s_toast = lv_obj_create(s_scr);
    lv_obj_set_pos(s_toast, 12, 246);
    lv_obj_set_size(s_toast, 216, 36);
    lv_obj_set_style_bg_color(s_toast, lv_color_hex(COLOR_PANEL), 0);
    lv_obj_set_style_bg_opa(s_toast, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_toast, 1, 0);
    lv_obj_set_style_border_color(s_toast, lv_color_hex(COLOR_TEAL), 0);
    lv_obj_set_style_radius(s_toast, 10, 0);
    lv_obj_set_style_pad_all(s_toast, 0, 0);
    lv_obj_clear_flag(s_toast, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *text = label(s_toast, 10, 9, event->title, COLOR_INK, &app_font_14_cjk);
    lv_obj_set_width(text, 196);
    lv_label_set_long_mode(text, LV_LABEL_LONG_DOT);
    s_toast_until = lv_tick_get() + 2500;
}

static void update_timer(lv_timer_t *timer)
{
    (void)timer;
    refresh_board();

    agent_notify_event_t event;
    while (agent_notify_pop(&event, 0)) {
        show_toast(&event);
    }

    if (s_toast && (int32_t)(lv_tick_get() - s_toast_until) >= 0) {
        lv_obj_delete(s_toast);
        s_toast = NULL;
    }
}

void demo_agent_notify_enter(void)
{
    build_screen();
    s_board_rev = UINT32_MAX;
    s_timer = lv_timer_create(update_timer, 250, NULL);
    refresh_board();
}

void demo_agent_notify_exit(void)
{
    if (s_timer) {
        lv_timer_del(s_timer);
        s_timer = NULL;
    }
    if (s_scr) {
        lv_obj_delete(s_scr);
        s_scr = NULL;
    }
    s_board = NULL;
    s_counts = NULL;
    s_toast = NULL;
    s_prev_valid = false;
}

esp_err_t demo_agent_notify_start(void)
{
    esp_err_t err = agent_notify_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "agent_notify_start failed: %s", esp_err_to_name(err));
        if (bsp_lvgl_lock(250)) {
            if (s_counts) {
                lv_label_set_text(s_counts, "启动失败");
                lv_obj_set_style_text_color(s_counts, lv_color_hex(COLOR_RED), 0);
            }
            bsp_lvgl_unlock();
        }
        return err;
    }
    agent_sfx_start();
    agent_sfx_play(AGENT_SFX_READY);
    return ESP_OK;
}

esp_err_t demo_agent_notify_stop(void)
{
    agent_sfx_stop();
    agent_notify_stop();
    return ESP_OK;
}

void demo_agent_notify_key(bsp_btn_t btn, bsp_btn_ev_t ev)
{
    if (ev != BSP_BTN_CLICK && ev != BSP_BTN_LONG) return;
    if (!bsp_lvgl_lock(250)) return;

    if (s_toast && btn == BSP_BTN_OK) {
        lv_obj_delete(s_toast);
        s_toast = NULL;
    } else if (s_board && btn == BSP_BTN_UP && ev == BSP_BTN_CLICK) {
        lv_obj_scroll_by_bounded(s_board, 0, 44, LV_ANIM_OFF);
    } else if (s_board && btn == BSP_BTN_DOWN && ev == BSP_BTN_CLICK) {
        lv_obj_scroll_by_bounded(s_board, 0, -44, LV_ANIM_OFF);
    } else if (s_board && btn == BSP_BTN_OK && ev == BSP_BTN_CLICK) {
        s_board_rev = UINT32_MAX;
        refresh_board();
    }

    bsp_lvgl_unlock();
}
