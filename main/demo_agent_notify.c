// main/demo_agent_notify.c —— Agent Link 页面：显示 Wi-Fi/电量状态，并接收通知卡片。
#include "demo.h"

#include "agent_notify.h"
#include "bsp_display.h"

#include "esp_log.h"
#include "lvgl.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "demo_agent";

LV_FONT_DECLARE(app_font_16_cjk);
LV_FONT_DECLARE(app_font_20_cjk);

#define COLOR_BG 0x08131A
#define COLOR_PANEL 0x102732
#define COLOR_INK 0xE5F4F2
#define COLOR_MUTED 0x8FB3B8
#define COLOR_TEAL 0x5EEAD4
#define COLOR_GREEN 0x4ADE80
#define COLOR_RED 0xFB7185
#define COLOR_AMBER 0xFBBF24

static lv_obj_t *s_scr;
static lv_obj_t *s_wifi_dot;
static lv_obj_t *s_wifi_label;
static lv_obj_t *s_ip_label;
static lv_obj_t *s_battery_label;
static lv_obj_t *s_hint_label;
static lv_obj_t *s_notify_scr;
static lv_obj_t *s_notify_title;
static lv_obj_t *s_notify_body;
static lv_timer_t *s_timer;
static bool s_notify_active;

static lv_obj_t *panel(lv_obj_t *parent, int x, int y, int w, int h, uint32_t color)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_radius(obj, 12, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_set_scrollbar_mode(obj, LV_SCROLLBAR_MODE_OFF);
    return obj;
}

static lv_obj_t *label(lv_obj_t *parent, int x, int y, const char *text, uint32_t color, const lv_font_t *font)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_set_pos(obj, x, y);
    lv_label_set_text(obj, text);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_text_font(obj, font, 0);
    return obj;
}

static lv_obj_t *separator(lv_obj_t *parent, int x, int y, int w)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, 1);
    lv_obj_set_style_bg_color(obj, lv_color_hex(0x1F4350), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_set_scrollbar_mode(obj, LV_SCROLLBAR_MODE_OFF);
    return obj;
}

static lv_obj_t *chip(lv_obj_t *parent, int x, int y, int w, int h, uint32_t color, const char *text)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_radius(obj, h / 2, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_set_scrollbar_mode(obj, LV_SCROLLBAR_MODE_OFF);

    lv_obj_t *text_obj = lv_label_create(obj);
    lv_label_set_text(text_obj, text);
    lv_obj_set_style_text_color(text_obj, lv_color_hex(0x08131A), 0);
    lv_obj_set_style_text_font(text_obj, &app_font_16_cjk, 0);
    lv_obj_center(text_obj);
    return obj;
}

static void build_home(void)
{
    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_scr, 0, 0);

    label(s_scr, 16, 16, "AGENT LINK", COLOR_TEAL, &lv_font_montserrat_20);
    label(s_scr, 16, 46, "DSH 通知接收器", COLOR_MUTED, &app_font_16_cjk);

    lv_obj_t *card = panel(s_scr, 12, 76, 216, 126, COLOR_PANEL);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(0x1F4350), 0);

    s_wifi_dot = lv_obj_create(card);
    lv_obj_set_pos(s_wifi_dot, 14, 14);
    lv_obj_set_size(s_wifi_dot, 8, 8);
    lv_obj_set_style_bg_color(s_wifi_dot, lv_color_hex(COLOR_MUTED), 0);
    lv_obj_set_style_bg_opa(s_wifi_dot, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_wifi_dot, 0, 0);
    lv_obj_set_style_radius(s_wifi_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_all(s_wifi_dot, 0, 0);
    lv_obj_set_scrollbar_mode(s_wifi_dot, LV_SCROLLBAR_MODE_OFF);

    s_wifi_label = label(card, 30, 8, "Wi-Fi：启动中…", COLOR_INK, &app_font_16_cjk);
    separator(card, 14, 32, 188);
    s_ip_label = label(card, 14, 38, "IP：--", COLOR_INK, &app_font_16_cjk);
    separator(card, 14, 58, 188);
    s_battery_label = label(card, 14, 64, "电量：--", COLOR_INK, &app_font_16_cjk);
    separator(card, 14, 84, 188);
    s_hint_label = label(card, 14, 92, "USB 串口初始化中…", COLOR_MUTED, &app_font_16_cjk);

    label(s_scr, 16, 216, "保持此页面打开", COLOR_MUTED, &app_font_16_cjk);
    label(s_scr, 16, 280, "长按 OK 返回", COLOR_MUTED, &app_font_16_cjk);

    lv_screen_load(s_scr);
}

static void refresh_status(void)
{
    agent_notify_state_t state;
    agent_notify_get_state(&state);

    char text[64];
    if (!state.started) {
        snprintf(text, sizeof(text), "Wi-Fi：关闭");
        if (s_wifi_dot) lv_obj_set_style_bg_color(s_wifi_dot, lv_color_hex(COLOR_RED), 0);
    } else if (state.wifi_connected) {
        snprintf(text, sizeof(text), "Wi-Fi：已连接");
        if (s_wifi_dot) lv_obj_set_style_bg_color(s_wifi_dot, lv_color_hex(COLOR_GREEN), 0);
    } else {
        snprintf(text, sizeof(text), "Wi-Fi：等待连接");
        if (s_wifi_dot) lv_obj_set_style_bg_color(s_wifi_dot, lv_color_hex(COLOR_AMBER), 0);
    }
    lv_label_set_text(s_wifi_label, text);

    snprintf(text, sizeof(text), "IP：%s", state.ip[0] ? state.ip : "--");
    lv_label_set_text(s_ip_label, text);

    if (state.battery_soc >= 0) {
        snprintf(text, sizeof(text), "电量：%d%% / %d mV", state.battery_soc, state.battery_mv);
    } else {
        snprintf(text, sizeof(text), "电量：-- / %d mV", state.battery_mv);
    }
    lv_label_set_text(s_battery_label, text);

    lv_label_set_text(s_hint_label,
                      state.serial_ready ? "USB 串口就绪" : "USB 串口不可用");
}

static void close_notification(void)
{
    if (!s_notify_active) return;
    s_notify_active = false;
    if (s_notify_scr) {
        lv_obj_delete(s_notify_scr);
        s_notify_scr = NULL;
    }
    s_notify_title = NULL;
    s_notify_body = NULL;
    if (s_scr) lv_screen_load(s_scr);
}

static void show_notification(const agent_notify_event_t *event)
{
    close_notification();

    uint32_t accent = COLOR_GREEN;
    const char *kicker = "任务完成";
    if (event->status == AGENT_NOTIFY_ERROR) {
        accent = COLOR_RED;
        kicker = "任务失败";
    } else if (event->status == AGENT_NOTIFY_INFO) {
        accent = COLOR_AMBER;
        kicker = "通知";
    }

    s_notify_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_notify_scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_notify_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s_notify_scr, 0, 0);

    label(s_notify_scr, 196, 18, "DSH", COLOR_MUTED, &app_font_16_cjk);
    chip(s_notify_scr, 16, 14, 92, 26, accent, kicker);
    s_notify_title = label(s_notify_scr, 16, 48, event->title, COLOR_INK, &app_font_20_cjk);
    lv_obj_set_width(s_notify_title, 208);
    lv_obj_set_height(s_notify_title, 52);
    lv_label_set_long_mode(s_notify_title, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_line_space(s_notify_title, 2, 0);

    lv_obj_t *card = panel(s_notify_scr, 12, 110, 216, 148, COLOR_PANEL);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(0x1F4350), 0);

    s_notify_body = lv_obj_create(card);
    lv_obj_set_pos(s_notify_body, 14, 14);
    lv_obj_set_size(s_notify_body, 188, 120);
    lv_obj_set_style_bg_opa(s_notify_body, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_notify_body, 0, 0);
    lv_obj_set_style_pad_all(s_notify_body, 0, 0);
    lv_obj_set_scrollbar_mode(s_notify_body, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_scroll_dir(s_notify_body, LV_DIR_VER);

    lv_obj_t *body = lv_label_create(s_notify_body);
    lv_obj_set_width(body, 180);
    lv_label_set_long_mode(body, LV_LABEL_LONG_WRAP);
    lv_label_set_text(body, event->summary[0] ? event->summary : "(无内容)");
    lv_obj_set_style_text_color(body, lv_color_hex(COLOR_INK), 0);
    lv_obj_set_style_text_font(body, &app_font_16_cjk, 0);
    lv_obj_set_style_text_line_space(body, 4, 0);

    label(s_notify_scr, 16, 280, "OK 关闭", COLOR_MUTED, &app_font_16_cjk);
    label(s_notify_scr, 132, 280, "上下键滚动", COLOR_MUTED, &app_font_16_cjk);

    s_notify_active = true;
    lv_screen_load(s_notify_scr);
    ESP_LOGI(TAG, "notification shown: %s", event->title);
}

static void update_timer(lv_timer_t *timer)
{
    (void)timer;
    refresh_status();

    agent_notify_event_t event;
    while (agent_notify_pop(&event, 0)) {
        show_notification(&event);
    }
}

void demo_agent_notify_enter(void)
{
    build_home();
    s_timer = lv_timer_create(update_timer, 1000, NULL);
    refresh_status();
}

void demo_agent_notify_exit(void)
{
    if (s_timer) {
        lv_timer_del(s_timer);
        s_timer = NULL;
    }
    close_notification();
    if (s_scr) {
        lv_obj_delete(s_scr);
        s_scr = NULL;
    }
    s_wifi_label = NULL;
    s_wifi_dot = NULL;
    s_ip_label = NULL;
    s_battery_label = NULL;
    s_hint_label = NULL;
}

esp_err_t demo_agent_notify_start(void)
{
    esp_err_t err = agent_notify_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "agent_notify_start failed: %s", esp_err_to_name(err));
        if (bsp_lvgl_lock(250)) {
            if (s_hint_label) {
                lv_label_set_text(s_hint_label, "Service start failed");
                lv_obj_set_style_text_color(s_hint_label, lv_color_hex(COLOR_RED), 0);
            }
            bsp_lvgl_unlock();
        }
        return err;
    }
    return ESP_OK;
}

esp_err_t demo_agent_notify_stop(void)
{
    agent_notify_stop();
    return ESP_OK;
}

void demo_agent_notify_key(bsp_btn_t btn, bsp_btn_ev_t ev)
{
    if (ev != BSP_BTN_CLICK && ev != BSP_BTN_LONG) return;
    if (!bsp_lvgl_lock(250)) return;

    if (s_notify_active) {
        if (btn == BSP_BTN_OK && (ev == BSP_BTN_CLICK || ev == BSP_BTN_LONG)) {
            close_notification();
        } else if (btn == BSP_BTN_UP && ev == BSP_BTN_CLICK && s_notify_body) {
            lv_obj_scroll_by(s_notify_body, 0, -48, LV_ANIM_OFF);
        } else if (btn == BSP_BTN_DOWN && ev == BSP_BTN_CLICK && s_notify_body) {
            lv_obj_scroll_by(s_notify_body, 0, 48, LV_ANIM_OFF);
        }
    } else if (btn == BSP_BTN_OK && ev == BSP_BTN_CLICK) {
        refresh_status();
    }

    bsp_lvgl_unlock();
}
