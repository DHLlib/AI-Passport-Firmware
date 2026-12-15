// main/demo_agent_notify.c —— Agent Link 会话看板：按项目分组显示运行/完成状态。
#include "demo.h"

#include "agent_notify.h"
#include "agent_sfx.h"
#include "bsp_battery.h"
#include "bsp_display.h"

#include "esp_log.h"
#include "lvgl.h"
#include "src/draw/lv_draw_arc.h"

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
#define SCREEN_OFF_MS 30000

static lv_obj_t *s_scr;
static lv_obj_t *s_board;
static lv_obj_t *s_counts;
static lv_obj_t *s_battery;
static lv_obj_t *s_agents;
static lv_obj_t *s_agents_empty;
static lv_obj_t *s_footer_ok;
static lv_obj_t *s_footer_scroll;
static lv_obj_t *s_toast;
static lv_obj_t *s_toast_text;
static lv_obj_t *s_empty;
static lv_timer_t *s_timer;
static uint32_t s_board_rev = UINT32_MAX;
static uint32_t s_toast_until;
static uint32_t s_agents_read_at;
static agent_notify_board_t s_board_snapshot;
static agent_notify_board_t s_prev_board;
static bool s_prev_valid;
static int s_battery_soc = -2;
static uint32_t s_battery_read_at;
static volatile bool s_screen_on = true;
static volatile uint32_t s_last_activity;

typedef struct {
    lv_obj_t *band;
    lv_obj_t *group;
    lv_obj_t *dot;
    lv_obj_t *name;
    lv_obj_t *status;
} board_row_t;

typedef enum {
    PAGE_SESSIONS = 0,
    PAGE_AGENTS,
} page_t;

typedef struct {
    lv_obj_t *ring;
    lv_obj_t *total;
    lv_obj_t *name;
    lv_obj_t *active;
    lv_obj_t *counts1;
    agent_notify_source_stats_t stats;
} agent_row_t;

static board_row_t s_rows[AGENT_NOTIFY_SESSION_MAX];
static agent_row_t s_agent_rows[AGENT_NOTIFY_SOURCE_MAX];
static int s_rows_created;
static int s_agent_rows_created;
static page_t s_page = PAGE_SESSIONS;

static void refresh_board(void);
static void refresh_agents(void);
static void apply_page_visibility(page_t page);
static void set_page(page_t page);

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

static void set_visible(lv_obj_t *obj, bool visible)
{
    if (!obj) return;
    if (visible) {
        lv_obj_clear_flag(obj, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

static void set_text(lv_obj_t *obj, const char *text)
{
    if (!obj) return;
    const char *current = lv_label_get_text(obj);
    if (!current || strcmp(current, text) != 0) {
        lv_label_set_text(obj, text);
    }
}

static void wake_screen(void)
{
    s_last_activity = lv_tick_get();
    if (s_screen_on) return;
    s_screen_on = true;
    s_battery_read_at = 0;
    bsp_display_backlight(100);
}

static void sleep_screen(void)
{
    if (!s_screen_on) return;
    s_screen_on = false;
    bsp_display_backlight(0);
}

static lv_obj_t *make_band(void)
{
    lv_obj_t *band = lv_obj_create(s_board);
    lv_obj_set_size(band, 224, 24);
    lv_obj_set_style_bg_color(band, lv_color_hex(COLOR_PANEL), 0);
    lv_obj_set_style_bg_opa(band, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(band, 0, 0);
    lv_obj_set_style_radius(band, 6, 0);
    lv_obj_set_style_pad_all(band, 0, 0);
    lv_obj_set_scrollbar_mode(band, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(band, LV_OBJ_FLAG_SCROLLABLE);
    set_visible(band, false);
    return band;
}

static void create_board_row(int i)
{
    board_row_t *row = &s_rows[i];
    row->band = make_band();

    row->group = label(s_board, 16, 0, "", COLOR_TEAL, &app_font_14_cjk);
    lv_obj_set_width(row->group, 208);
    lv_label_set_long_mode(row->group, LV_LABEL_LONG_DOT);
    set_visible(row->group, false);

    row->dot = dot(s_board, 14, 0, COLOR_GREY);
    set_visible(row->dot, false);

    row->name = label(s_board, 26, 0, "", COLOR_INK, &app_font_14_cjk);
    lv_obj_set_width(row->name, 174);
    lv_label_set_long_mode(row->name, LV_LABEL_LONG_DOT);
    set_visible(row->name, false);

    row->status = label(s_board, 204, 0, "", COLOR_GREY, &app_font_14_cjk);
    lv_obj_set_width(row->status, 28);
    lv_obj_set_style_text_align(row->status, LV_TEXT_ALIGN_RIGHT, 0);
    set_visible(row->status, false);
}

static void destroy_board_row(int i)
{
    board_row_t *row = &s_rows[i];
    if (row->band) lv_obj_delete(row->band);
    if (row->group) lv_obj_delete(row->group);
    if (row->dot) lv_obj_delete(row->dot);
    if (row->name) lv_obj_delete(row->name);
    if (row->status) lv_obj_delete(row->status);
    row->band = NULL;
    row->group = NULL;
    row->dot = NULL;
    row->name = NULL;
    row->status = NULL;
}

static void build_rows(void)
{
    memset(s_rows, 0, sizeof(s_rows));
    s_rows_created = 0;
    s_empty = label(s_board, 0, 0, "暂无会话", COLOR_MUTED, &app_font_14_cjk);
    lv_obj_center(s_empty);
    set_visible(s_empty, false);
}

static void agent_ring_draw(lv_event_t *event)
{
    lv_obj_t *obj = lv_event_get_target(event);
    agent_row_t *row = lv_event_get_user_data(event);
    lv_layer_t *layer = lv_event_get_layer(event);
    if (!obj || !row || !layer) return;

    lv_area_t coords;
    lv_obj_get_coords(obj, &coords);
    lv_point_t center = { coords.x1 + 22, coords.y1 + 22 };
    const int radius = 18;
    const int width = 5;

    lv_draw_arc_dsc_t dsc;
    lv_draw_arc_dsc_init(&dsc);
    dsc.center = center;
    dsc.radius = radius;
    dsc.width = width;
    dsc.start_angle = 0;
    dsc.end_angle = 360;
    dsc.color = lv_color_hex(COLOR_PANEL);
    dsc.opa = LV_OPA_COVER;
    lv_draw_arc(layer, &dsc);

    int total = row->stats.total;
    if (total <= 0) return;

    const int values[3] = {
        row->stats.running,
        row->stats.done,
        row->stats.error,
    };
    const uint32_t colors[3] = {
        COLOR_ORANGE,
        COLOR_GREEN,
        COLOR_RED,
    };

    float start = 0;
    for (int i = 0; i < 3; ++i) {
        if (values[i] <= 0) continue;
        float span = 360.0f * (float)values[i] / (float)total;
        float gap = span > 8.0f ? 2.0f : 0.0f;
        dsc.start_angle = start + gap;
        dsc.end_angle = start + span - gap;
        dsc.color = lv_color_hex(colors[i]);
        dsc.rounded = 1;
        lv_draw_arc(layer, &dsc);
        start += span;
    }
}

static void create_agent_row(int i)
{
    agent_row_t *row = &s_agent_rows[i];
    int y = i * 54;
    memset(&row->stats, 0, sizeof(row->stats));

    row->ring = lv_obj_create(s_agents);
    lv_obj_set_pos(row->ring, 12, y);
    lv_obj_set_size(row->ring, 44, 44);
    lv_obj_set_style_bg_opa(row->ring, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row->ring, 0, 0);
    lv_obj_set_style_pad_all(row->ring, 0, 0);
    lv_obj_clear_flag(row->ring, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(row->ring, agent_ring_draw, LV_EVENT_DRAW_MAIN, row);

    row->total = label(row->ring, 0, 0, "0", COLOR_INK, &app_font_14_cjk);
    lv_obj_center(row->total);

    row->name = label(s_agents, 64, y + 1, "", COLOR_INK, &app_font_14_cjk);
    lv_obj_set_width(row->name, 112);
    lv_label_set_long_mode(row->name, LV_LABEL_LONG_DOT);

    row->active = label(s_agents, 178, y + 1, "", COLOR_MUTED, &app_font_14_cjk);
    lv_obj_set_width(row->active, 62);
    lv_obj_set_style_text_align(row->active, LV_TEXT_ALIGN_RIGHT, 0);

    row->counts1 = label(s_agents, 64, y + 21, "", COLOR_MUTED, &app_font_14_cjk);
    lv_obj_set_width(row->counts1, 170);
}

static void destroy_agent_row(int i)
{
    agent_row_t *row = &s_agent_rows[i];
    if (row->ring) lv_obj_delete(row->ring);
    if (row->name) lv_obj_delete(row->name);
    if (row->active) lv_obj_delete(row->active);
    if (row->counts1) lv_obj_delete(row->counts1);
    row->ring = NULL;
    row->total = NULL;
    row->name = NULL;
    row->active = NULL;
    row->counts1 = NULL;
}

static void build_agents_page(void)
{
    s_agents = lv_obj_create(s_scr);
    lv_obj_set_pos(s_agents, 0, 40);
    lv_obj_set_size(s_agents, BOARD_WIDTH, BOARD_HEIGHT);
    lv_obj_set_style_bg_opa(s_agents, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_agents, 0, 0);
    lv_obj_set_style_pad_all(s_agents, 0, 0);
    lv_obj_set_scrollbar_mode(s_agents, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_scroll_dir(s_agents, LV_DIR_VER);

    memset(s_agent_rows, 0, sizeof(s_agent_rows));
    s_agent_rows_created = 0;
    s_agents_empty = label(s_agents, 0, 0, "暂无 Agent", COLOR_MUTED, &app_font_14_cjk);
    lv_obj_center(s_agents_empty);
    set_visible(s_agents_empty, false);
    set_visible(s_agents, false);
}

static void build_screen(void)
{
    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_scr, 0, 0);

    label(s_scr, 16, 12, "Notice", COLOR_TEAL, &app_font_20_cjk);

    s_counts = label(s_scr, 0, 16, "0 运行", COLOR_MUTED, &app_font_14_cjk);
    lv_obj_set_width(s_counts, 86);
    lv_obj_set_style_text_align(s_counts, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_align(s_counts, LV_ALIGN_TOP_RIGHT, -60, 16);

    s_battery = label(s_scr, 0, 17, "", COLOR_MUTED, &app_font_14_cjk);
    lv_obj_set_width(s_battery, 40);
    lv_obj_set_style_text_align(s_battery, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_align(s_battery, LV_ALIGN_TOP_RIGHT, -16, 17);

    s_board = lv_obj_create(s_scr);
    lv_obj_set_pos(s_board, 0, 40);
    lv_obj_set_size(s_board, BOARD_WIDTH, BOARD_HEIGHT);
    lv_obj_set_style_bg_opa(s_board, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_board, 0, 0);
    lv_obj_set_style_pad_all(s_board, 0, 0);
    lv_obj_set_scrollbar_mode(s_board, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_scroll_dir(s_board, LV_DIR_VER);

    build_rows();
    build_agents_page();

    s_footer_ok = label(s_scr, 12, 286, "OK 切换", COLOR_MUTED, &app_font_14_cjk);
    s_footer_scroll = label(s_scr, 92, 286, "上下滚动", COLOR_MUTED, &app_font_14_cjk);
    label(s_scr, 170, 286, "长按菜单", COLOR_MUTED, &app_font_14_cjk);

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
    s_toast_text = label(s_toast, 10, 9, "", COLOR_INK, &app_font_14_cjk);
    lv_obj_set_width(s_toast_text, 196);
    lv_label_set_long_mode(s_toast_text, LV_LABEL_LONG_DOT);
    set_visible(s_toast, false);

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

    char count_text[32];
    snprintf(count_text, sizeof(count_text), "%d 运行", board->running);
    set_text(s_counts, count_text);
    lv_obj_set_style_text_color(s_counts,
                                lv_color_hex(board->running > 0 ? COLOR_ORANGE : COLOR_MUTED), 0);

    int count = board->count;
    if (count > AGENT_NOTIFY_SESSION_MAX) count = AGENT_NOTIFY_SESSION_MAX;
    while (s_rows_created < count) {
        create_board_row(s_rows_created);
        ++s_rows_created;
    }
    while (s_rows_created > count) {
        --s_rows_created;
        destroy_board_row(s_rows_created);
    }

    int y = 2;
    char source[AGENT_NOTIFY_SOURCE_NAME_MAX] = "";
    char project[AGENT_NOTIFY_PROJECT_MAX] = "";

    for (int i = 0; i < count; ++i) {
        const agent_notify_session_t *session = &board->sessions[i];
        board_row_t *row = &s_rows[i];
        const char *agent = session->source[0] ? session->source : "Agent";
        bool new_group = strcmp(source, agent) != 0 || strcmp(project, session->project) != 0;

        set_visible(row->band, new_group);
        set_visible(row->group, new_group);
        if (new_group) {
            if (i > 0) y += 8;
            lv_obj_set_pos(row->band, 8, y - 2);
            char group[AGENT_NOTIFY_SOURCE_NAME_MAX + AGENT_NOTIFY_PROJECT_MAX + 2];
            snprintf(group, sizeof(group), "%s/%s", agent, session->project);
            set_text(row->group, group);
            lv_obj_set_pos(row->group, 16, y + 3);
            snprintf(source, sizeof(source), "%s", agent);
            snprintf(project, sizeof(project), "%s", session->project);
            y += 24;
        }

        uint32_t color = session_color(session->state);
        set_visible(row->dot, true);
        lv_obj_set_pos(row->dot, 14, y + 6);
        lv_obj_set_style_bg_color(row->dot, lv_color_hex(color), 0);

        set_visible(row->name, true);
        set_text(row->name, session->session);
        lv_obj_set_pos(row->name, 26, y);

        set_visible(row->status, true);
        set_text(row->status, session_text(session->state));
        lv_obj_set_style_text_color(row->status, lv_color_hex(color), 0);
        lv_obj_set_pos(row->status, 204, y);

        y += 22;
    }

    set_visible(s_empty, count == 0);
}

static void refresh_board(void)
{
    agent_notify_get_board(&s_board_snapshot);
    if (s_board_snapshot.revision == s_board_rev) return;
    s_board_rev = s_board_snapshot.revision;
    if (s_page == PAGE_AGENTS) {
        apply_page_visibility(PAGE_SESSIONS);
    }
    wake_screen();
    rebuild_board(&s_board_snapshot);
}

static void apply_page_visibility(page_t page)
{
    s_page = page;
    set_visible(s_board, page == PAGE_SESSIONS);
    set_visible(s_agents, page == PAGE_AGENTS);
    set_visible(s_footer_scroll, page == PAGE_SESSIONS || page == PAGE_AGENTS);
    set_text(s_footer_ok, page == PAGE_SESSIONS ? "OK 切换" : "OK 返回");
}

static void refresh_agents(void)
{
    agent_notify_get_board(&s_board_snapshot);
    int count = s_board_snapshot.source_count;
    if (count > AGENT_NOTIFY_SOURCE_MAX) count = AGENT_NOTIFY_SOURCE_MAX;
    while (s_agent_rows_created < count) {
        create_agent_row(s_agent_rows_created);
        ++s_agent_rows_created;
    }
    while (s_agent_rows_created > count) {
        --s_agent_rows_created;
        destroy_agent_row(s_agent_rows_created);
    }
    int active = 0;

    for (int i = 0; i < count; ++i) {
        agent_row_t *row = &s_agent_rows[i];

        agent_notify_source_stats_t previous = row->stats;
        row->stats = s_board_snapshot.sources[i];
        bool counts_changed = previous.total != row->stats.total ||
                              previous.running != row->stats.running ||
                              previous.done != row->stats.done ||
                              previous.error != row->stats.error;
        if (row->stats.active) ++active;

        char total[8];
        snprintf(total, sizeof(total), "%d", row->stats.total);
        set_text(row->total, total);
        set_text(row->name, row->stats.name);

        char age[24];
        if (row->stats.age_ms < 1000) {
            snprintf(age, sizeof(age), "刚刚");
        } else {
            snprintf(age, sizeof(age), "%u 秒前", (unsigned)(row->stats.age_ms / 1000));
        }
        set_text(row->active, age);
        lv_obj_set_style_text_color(row->active,
                                    lv_color_hex(row->stats.age_ms <= 5000 ? COLOR_GREEN : COLOR_MUTED), 0);

        char line1[64];
        snprintf(line1, sizeof(line1), "运行 %d · 完成 %d · 失败 %d",
                 row->stats.running, row->stats.done, row->stats.error);
        set_text(row->counts1, line1);

        set_visible(row->ring, true);
        set_visible(row->name, true);
        set_visible(row->active, true);
        set_visible(row->counts1, true);
        // 时间文本每秒变化不应触发圆弧重绘，只在计数变化时失效。
        if (counts_changed) lv_obj_invalidate(row->ring);
    }

    set_visible(s_agents_empty, count == 0);
    char header[24];
    snprintf(header, sizeof(header), "%d 已连接", active);
    set_text(s_counts, header);
    lv_obj_set_style_text_color(s_counts, lv_color_hex(active > 0 ? COLOR_GREEN : COLOR_MUTED), 0);
}

static void set_page(page_t page)
{
    if (page == s_page) return;
    // 行对象跨页保留，切页只切换容器可见性，避免每次按键重新分配 LVGL 对象。
    apply_page_visibility(page);
    if (page == PAGE_AGENTS) {
        s_agents_read_at = 0;
        refresh_agents();
    } else {
        refresh_board();
    }
}

static void show_toast(const agent_notify_event_t *event)
{
    if (s_page == PAGE_AGENTS) set_page(PAGE_SESSIONS);
    wake_screen();
    agent_sfx_play(AGENT_SFX_NOTIFY);
    if (!s_toast || !s_toast_text) return;
    set_text(s_toast_text, event->title);
    s_toast_until = lv_tick_get() + 2500;
    set_visible(s_toast, true);
}

static void update_battery(void)
{
    uint32_t now = lv_tick_get();
    if (s_battery_read_at != 0 && (int32_t)(now - s_battery_read_at) < 10000) return;
    s_battery_read_at = now;

    int soc = bsp_battery_soc();
    s_battery_soc = soc;
    char text[8];
    if (soc < 0) {
        snprintf(text, sizeof(text), "--%%");
    } else {
        if (soc > 100) soc = 100;
        snprintf(text, sizeof(text), "%d%%", soc);
    }
    set_text(s_battery, text);

    uint32_t color = COLOR_GREY;
    if (s_battery_soc >= 50) color = COLOR_GREEN;
    else if (s_battery_soc >= 20) color = COLOR_ORANGE;
    else if (s_battery_soc >= 0) color = COLOR_RED;
    if (s_battery) lv_obj_set_style_text_color(s_battery, lv_color_hex(color), 0);
}

static void update_timer(lv_timer_t *timer)
{
    (void)timer;
    if (s_screen_on) update_battery();
    refresh_board();

    agent_notify_event_t event;
    while (agent_notify_pop(&event, 0)) {
        show_toast(&event);
    }

    if (s_toast && (int32_t)(lv_tick_get() - s_toast_until) >= 0) {
        set_visible(s_toast, false);
    }

    if (s_screen_on && (int32_t)(lv_tick_get() - s_last_activity) >= SCREEN_OFF_MS) {
        sleep_screen();
    }

    if (s_screen_on && s_page == PAGE_AGENTS &&
        (s_agents_read_at == 0 || (int32_t)(lv_tick_get() - s_agents_read_at) >= 1000)) {
        s_agents_read_at = lv_tick_get();
        refresh_agents();
    }
}

void demo_agent_notify_enter(void)
{
    build_screen();
    apply_page_visibility(PAGE_SESSIONS);
    s_board_rev = UINT32_MAX;
    s_screen_on = false;
    wake_screen();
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
    s_battery = NULL;
    s_agents = NULL;
    s_agents_empty = NULL;
    s_footer_ok = NULL;
    s_footer_scroll = NULL;
    s_toast = NULL;
    s_toast_text = NULL;
    s_empty = NULL;
    for (int i = 0; i < AGENT_NOTIFY_SOURCE_MAX; ++i) {
        s_agent_rows[i].ring = NULL;
        s_agent_rows[i].total = NULL;
        s_agent_rows[i].name = NULL;
        s_agent_rows[i].active = NULL;
        s_agent_rows[i].counts1 = NULL;
    }
    for (int i = 0; i < AGENT_NOTIFY_SESSION_MAX; ++i) {
        s_rows[i].band = NULL;
        s_rows[i].group = NULL;
        s_rows[i].dot = NULL;
        s_rows[i].name = NULL;
        s_rows[i].status = NULL;
    }
    s_prev_valid = false;
    s_rows_created = 0;
    s_agent_rows_created = 0;
    s_screen_on = true;
    bsp_display_backlight(100);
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
    if (!s_screen_on) {
        wake_screen();
        return;
    }
    if (!bsp_lvgl_lock(250)) return;

    if (s_toast && !lv_obj_has_flag(s_toast, LV_OBJ_FLAG_HIDDEN) && btn == BSP_BTN_OK) {
        set_visible(s_toast, false);
    } else if (btn == BSP_BTN_OK && ev == BSP_BTN_CLICK) {
        set_page(s_page == PAGE_SESSIONS ? PAGE_AGENTS : PAGE_SESSIONS);
    } else if ((btn == BSP_BTN_UP || btn == BSP_BTN_DOWN) && ev == BSP_BTN_CLICK) {
        lv_obj_t *target = s_page == PAGE_SESSIONS ? s_board : s_agents;
        if (target) {
            lv_obj_scroll_by_bounded(target, 0, btn == BSP_BTN_UP ? 44 : -44, LV_ANIM_OFF);
        }
    }

    bsp_lvgl_unlock();
}
