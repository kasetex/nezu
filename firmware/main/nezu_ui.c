#include "nezu_ui.h"
#include <stdio.h>
#include <string.h>
#include "lvgl.h"
#include "bsp/esp-bsp.h"

/* Liquid Glass Palette (AMOLED-tuned) */
#define COL_BG_VOID      lv_color_hex(0x04060C)
#define COL_GLASS_FILL   lv_color_hex(0x10192C)
#define COL_GLASS_LIGHT  lv_color_hex(0x1B2945)
#define COL_GLASS_RIM    lv_color_hex(0xA6D8FF)
#define COL_CYAN         lv_color_hex(0x38E4FF)
#define COL_VIOLET       lv_color_hex(0x9D7BFF)
#define COL_MINT         lv_color_hex(0x34F5C5)
#define COL_AMBER        lv_color_hex(0xFFB84D)
#define COL_ROSE         lv_color_hex(0xFF5C8A)
#define COL_TEXT_HI      lv_color_hex(0xF3F8FF)
#define COL_TEXT_MID     lv_color_hex(0x9CB3D1)
#define COL_TEXT_DIM     lv_color_hex(0x5E7391)

static nezu_ui_callbacks_t s_cbs;

/* Shared styles */
static lv_style_t s_st_card;
static lv_style_t s_st_pill;
static lv_style_t s_st_btn;
static lv_style_t s_st_btn_pressed;

/* Top bar & dock */
static lv_obj_t *s_lbl_clock;
static lv_obj_t *s_pill_link;
static lv_obj_t *s_lbl_link;
static lv_obj_t *s_lbl_bat_top;
static lv_obj_t *s_tileview;
static lv_obj_t *s_tiles[4];
static lv_obj_t *s_dock_btns[4];
static lv_obj_t *s_dock_lbls[4];
static int s_active_tile = 0;

/* Screen 0: Audio Overlay (esp32-glassui) */
static lv_obj_t *s_lbl_audio_app;
static lv_obj_t *s_lbl_audio_title;
static lv_obj_t *s_lbl_audio_artist;
static lv_obj_t *s_lbl_play_icon;
static lv_obj_t *s_slider_pc_vol;
static lv_obj_t *s_lbl_pc_vol;
static lv_obj_t *s_spec_bars[NEZU_SPECTRUM_BARS];
static uint8_t s_spec_target[NEZU_SPECTRUM_BARS];
static uint8_t s_spec_cur[NEZU_SPECTRUM_BARS];
static bool s_audio_playing = false;
static bool s_audio_muted = false;
static bool s_updating_pc_vol = false;

/* Screen 1: Notifications */
typedef struct {
    uint32_t id;
    char app[24];
    char title[48];
    char body[96];
    char time_str[12];
    int urgency;
} notif_item_t;

static notif_item_t s_notifs[NEZU_MAX_NOTIFS];
static int s_notif_count = 0;
static lv_obj_t *s_lbl_notif_count;
static lv_obj_t *s_notif_list;
static lv_obj_t *s_lbl_notif_empty;

/* Screen 2: Voice AI & Remote Tasks */
static const char *s_asst_ids[4] = { "claude", "codex", "antigravity", "desktop" };
static const char *s_asst_labels[4] = { "Claude", "Codex", "AGY", "Desk" };
static int s_asst_idx = 0;
static lv_obj_t *s_asst_btns[4];
static lv_obj_t *s_voice_orb;
static lv_obj_t *s_voice_ring;
static lv_obj_t *s_lbl_voice_state;
static lv_obj_t *s_lbl_voice_text;
static volatile nezu_ai_state_t s_ai_state = NEZU_AI_IDLE;
static int s_orb_pulse = 0;

static char s_task_ids[NEZU_MAX_TASKS][32] = { "status", "tests", "summary", "lock" };
static char s_task_labels[NEZU_MAX_TASKS][24] = { "Git Status", "Run Tests", "Summarize", "Lock PC" };
static lv_obj_t *s_task_btns[NEZU_MAX_TASKS];
static lv_obj_t *s_task_lbls[NEZU_MAX_TASKS];

/* Screen 3: Settings & Telemetry */
static lv_obj_t *s_slider_bright;
static lv_obj_t *s_lbl_bright_val;
static lv_obj_t *s_slider_dev_vol;
static lv_obj_t *s_lbl_dev_vol_val;
static lv_obj_t *s_bar_bat;
static lv_obj_t *s_lbl_bat_pct;
static lv_obj_t *s_lbl_bat_mv;
static lv_obj_t *s_lbl_pwr_status;
static lv_obj_t *s_btn_wifi;
static lv_obj_t *s_lbl_wifi;
static int s_brightness = 80;
static bool s_dimmed = false;

static void init_styles(void)
{
    lv_style_init(&s_st_card);
    lv_style_set_bg_color(&s_st_card, COL_GLASS_FILL);
    lv_style_set_bg_opa(&s_st_card, LV_OPA_70);
    lv_style_set_border_color(&s_st_card, COL_GLASS_RIM);
    lv_style_set_border_opa(&s_st_card, LV_OPA_30);
    lv_style_set_border_width(&s_st_card, 1);
    lv_style_set_radius(&s_st_card, 22);
    lv_style_set_shadow_color(&s_st_card, lv_color_hex(0x001A33));
    lv_style_set_shadow_width(&s_st_card, 18);
    lv_style_set_shadow_opa(&s_st_card, LV_OPA_40);
    lv_style_set_pad_all(&s_st_card, 14);

    lv_style_init(&s_st_pill);
    lv_style_set_bg_color(&s_st_pill, COL_GLASS_LIGHT);
    lv_style_set_bg_opa(&s_st_pill, LV_OPA_80);
    lv_style_set_border_color(&s_st_pill, COL_GLASS_RIM);
    lv_style_set_border_opa(&s_st_pill, LV_OPA_30);
    lv_style_set_border_width(&s_st_pill, 1);
    lv_style_set_radius(&s_st_pill, LV_RADIUS_CIRCLE);

    lv_style_init(&s_st_btn);
    lv_style_set_bg_color(&s_st_btn, COL_GLASS_LIGHT);
    lv_style_set_bg_opa(&s_st_btn, LV_OPA_80);
    lv_style_set_border_color(&s_st_btn, COL_GLASS_RIM);
    lv_style_set_border_opa(&s_st_btn, LV_OPA_30);
    lv_style_set_border_width(&s_st_btn, 1);
    lv_style_set_radius(&s_st_btn, 18);
    lv_style_set_shadow_width(&s_st_btn, 0);

    lv_style_init(&s_st_btn_pressed);
    lv_style_set_bg_color(&s_st_btn_pressed, COL_CYAN);
    lv_style_set_bg_opa(&s_st_btn_pressed, LV_OPA_40);
    lv_style_set_border_color(&s_st_btn_pressed, COL_CYAN);
    lv_style_set_border_opa(&s_st_btn_pressed, LV_OPA_80);
}

static void add_aurora_orb(lv_obj_t *parent, int x, int y, int size, lv_color_t col, lv_opa_t opa)
{
    lv_obj_t *orb = lv_obj_create(parent);
    lv_obj_remove_style_all(orb);
    lv_obj_set_size(orb, size, size);
    lv_obj_set_pos(orb, x, y);
    lv_obj_set_style_radius(orb, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(orb, col, 0);
    lv_obj_set_style_bg_opa(orb, opa, 0);
    lv_obj_set_style_shadow_color(orb, col, 0);
    lv_obj_set_style_shadow_width(orb, size / 2, 0);
    lv_obj_set_style_shadow_opa(orb, opa, 0);
    lv_obj_clear_flag(orb, LV_OBJ_FLAG_CLICKABLE);
}

static void update_dock_highlight(int idx)
{
    s_active_tile = idx;
    for (int i = 0; i < 4; i++) {
        if (i == idx) {
            lv_obj_set_style_bg_color(s_dock_btns[i], COL_CYAN, 0);
            lv_obj_set_style_bg_opa(s_dock_btns[i], LV_OPA_30, 0);
            lv_obj_set_style_border_color(s_dock_btns[i], COL_CYAN, 0);
            lv_obj_set_style_border_opa(s_dock_btns[i], LV_OPA_70, 0);
            lv_obj_set_style_border_width(s_dock_btns[i], 1, 0);
            lv_obj_set_style_text_color(s_dock_lbls[i], COL_TEXT_HI, 0);
        } else {
            lv_obj_set_style_bg_opa(s_dock_btns[i], LV_OPA_TRANSP, 0);
            lv_obj_set_style_border_width(s_dock_btns[i], 0, 0);
            lv_obj_set_style_text_color(s_dock_lbls[i], COL_TEXT_MID, 0);
        }
    }
}

static void on_dock_click(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    lv_tileview_set_tile_by_index(s_tileview, idx, 0, LV_ANIM_ON);
    update_dock_highlight(idx);
}

static void on_tile_changed(lv_event_t *e)
{
    lv_obj_t *act = lv_tileview_get_tile_active(s_tileview);
    for (int i = 0; i < 4; i++) {
        if (act == s_tiles[i]) {
            update_dock_highlight(i);
            break;
        }
    }
}

/* ==================== Screen 0: Audio Overlay ==================== */
static void on_media_btn(lv_event_t *e)
{
    const char *cmd = (const char *)lv_event_get_user_data(e);
    if (strcmp(cmd, "play_pause") == 0) {
        s_audio_playing = !s_audio_playing;
        lv_label_set_text(s_lbl_play_icon, s_audio_playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    }
    if (s_cbs.on_media_cmd) s_cbs.on_media_cmd(cmd, 0);
}

static void on_pc_vol_changed(lv_event_t *e)
{
    if (s_updating_pc_vol) return;
    int v = (int)lv_slider_get_value(s_slider_pc_vol);
    lv_label_set_text_fmt(s_lbl_pc_vol, "%d%%", v);
    if (s_cbs.on_media_cmd) s_cbs.on_media_cmd("vol", v);
}

static void build_audio_screen(lv_obj_t *parent)
{
    /* Now Playing glass card */
    lv_obj_t *card = lv_obj_create(parent);
    lv_obj_add_style(card, &s_st_card, 0);
    lv_obj_set_size(card, 444, 114);
    lv_obj_align(card, LV_ALIGN_TOP_MID, 0, 6);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *app_pill = lv_obj_create(card);
    lv_obj_add_style(app_pill, &s_st_pill, 0);
    lv_obj_set_size(app_pill, LV_SIZE_CONTENT, 24);
    lv_obj_set_style_pad_hor(app_pill, 10, 0);
    lv_obj_set_style_pad_ver(app_pill, 2, 0);
    lv_obj_align(app_pill, LV_ALIGN_TOP_LEFT, 0, -2);
    lv_obj_clear_flag(app_pill, LV_OBJ_FLAG_SCROLLABLE);

    s_lbl_audio_app = lv_label_create(app_pill);
    lv_label_set_text(s_lbl_audio_app, "PC AUDIO");
    lv_obj_set_style_text_font(s_lbl_audio_app, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_lbl_audio_app, COL_CYAN, 0);
    lv_obj_center(s_lbl_audio_app);

    s_lbl_audio_title = lv_label_create(card);
    lv_label_set_text(s_lbl_audio_title, "Waiting for media...");
    lv_label_set_long_mode(s_lbl_audio_title, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_width(s_lbl_audio_title, 412);
    lv_obj_set_style_text_font(s_lbl_audio_title, &lv_font_montserrat_22, 0);
    lv_obj_set_style_text_color(s_lbl_audio_title, COL_TEXT_HI, 0);
    lv_obj_align(s_lbl_audio_title, LV_ALIGN_TOP_LEFT, 0, 28);

    s_lbl_audio_artist = lv_label_create(card);
    lv_label_set_text(s_lbl_audio_artist, "Connect nezu-daemon over USB or Wi-Fi");
    lv_label_set_long_mode(s_lbl_audio_artist, LV_LABEL_LONG_DOT);
    lv_obj_set_width(s_lbl_audio_artist, 412);
    lv_obj_set_style_text_font(s_lbl_audio_artist, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_audio_artist, COL_TEXT_MID, 0);
    lv_obj_align(s_lbl_audio_artist, LV_ALIGN_BOTTOM_LEFT, 0, 2);

    /* 16-band liquid glass spectrum visualizer card */
    lv_obj_t *spec_card = lv_obj_create(parent);
    lv_obj_add_style(spec_card, &s_st_card, 0);
    lv_obj_set_size(spec_card, 444, 118);
    lv_obj_align(spec_card, LV_ALIGN_TOP_MID, 0, 128);
    lv_obj_clear_flag(spec_card, LV_OBJ_FLAG_SCROLLABLE);

    for (int i = 0; i < NEZU_SPECTRUM_BARS; i++) {
        lv_obj_t *bar = lv_obj_create(spec_card);
        lv_obj_remove_style_all(bar);
        lv_obj_set_size(bar, 18, 12);
        lv_obj_align(bar, LV_ALIGN_BOTTOM_LEFT, 4 + i * 26, -2);
        lv_obj_set_style_radius(bar, 9, 0);
        /* Gradient across spectrum from cyan -> violet -> mint */
        lv_color_t c = (i < 6) ? COL_CYAN : ((i < 11) ? COL_VIOLET : COL_MINT);
        lv_obj_set_style_bg_color(bar, c, 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_90, 0);
        lv_obj_set_style_shadow_color(bar, c, 0);
        lv_obj_set_style_shadow_width(bar, 10, 0);
        lv_obj_set_style_shadow_opa(bar, LV_OPA_50, 0);
        s_spec_bars[i] = bar;
    }

    /* Controls + Volume glass bar */
    lv_obj_t *ctrl_card = lv_obj_create(parent);
    lv_obj_add_style(ctrl_card, &s_st_card, 0);
    lv_obj_set_size(ctrl_card, 444, 108);
    lv_obj_align(ctrl_card, LV_ALIGN_TOP_MID, 0, 254);
    lv_obj_clear_flag(ctrl_card, LV_OBJ_FLAG_SCROLLABLE);

    /* Prev / Play-Pause / Next */
    const char *cmds[3] = { "prev", "play_pause", "next" };
    const char *icons[3] = { LV_SYMBOL_PREV, LV_SYMBOL_PLAY, LV_SYMBOL_NEXT };
    int xs[3] = { -110, 0, 110 };

    for (int i = 0; i < 3; i++) {
        lv_obj_t *b = lv_button_create(ctrl_card);
        lv_obj_add_style(b, &s_st_btn, 0);
        lv_obj_add_style(b, &s_st_btn_pressed, LV_STATE_PRESSED);
        lv_obj_set_size(b, (i == 1) ? 74 : 58, 44);
        lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
        if (i == 1) {
            lv_obj_set_style_bg_color(b, COL_CYAN, 0);
            lv_obj_set_style_bg_opa(b, LV_OPA_30, 0);
            lv_obj_set_style_border_color(b, COL_CYAN, 0);
            lv_obj_set_style_border_opa(b, LV_OPA_80, 0);
        }
        lv_obj_align(b, LV_ALIGN_TOP_MID, xs[i], -2);
        lv_obj_add_event_cb(b, on_media_btn, LV_EVENT_CLICKED, (void *)cmds[i]);

        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, icons[i]);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(l, COL_TEXT_HI, 0);
        lv_obj_center(l);
        if (i == 1) s_lbl_play_icon = l;
    }

    /* Host Volume Slider */
    lv_obj_t *vol_ico = lv_label_create(ctrl_card);
    lv_label_set_text(vol_ico, LV_SYMBOL_VOLUME_MAX);
    lv_obj_set_style_text_color(vol_ico, COL_CYAN, 0);
    lv_obj_align(vol_ico, LV_ALIGN_BOTTOM_LEFT, 2, -2);

    s_slider_pc_vol = lv_slider_create(ctrl_card);
    lv_slider_set_range(s_slider_pc_vol, 0, 100);
    lv_slider_set_value(s_slider_pc_vol, 60, LV_ANIM_OFF);
    lv_obj_set_size(s_slider_pc_vol, 310, 12);
    lv_obj_align(s_slider_pc_vol, LV_ALIGN_BOTTOM_MID, -4, -5);
    lv_obj_set_style_bg_color(s_slider_pc_vol, COL_GLASS_LIGHT, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_slider_pc_vol, COL_CYAN, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_slider_pc_vol, COL_TEXT_HI, LV_PART_KNOB);
    lv_obj_set_style_pad_all(s_slider_pc_vol, 5, LV_PART_KNOB);
    lv_obj_add_event_cb(s_slider_pc_vol, on_pc_vol_changed, LV_EVENT_VALUE_CHANGED, NULL);

    s_lbl_pc_vol = lv_label_create(ctrl_card);
    lv_label_set_text(s_lbl_pc_vol, "60%");
    lv_obj_set_style_text_font(s_lbl_pc_vol, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_pc_vol, COL_TEXT_MID, 0);
    lv_obj_align(s_lbl_pc_vol, LV_ALIGN_BOTTOM_RIGHT, 0, -2);
}

/* ==================== Screen 1: Notifications ==================== */
static void rebuild_notif_list(void);

static void on_notif_card_click(lv_event_t *e)
{
    uint32_t id = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    if (s_cbs.on_notif_ack) s_cbs.on_notif_ack(id, "dismiss");
    for (int i = 0; i < s_notif_count; i++) {
        if (s_notifs[i].id == id) {
            memmove(&s_notifs[i], &s_notifs[i + 1], sizeof(notif_item_t) * (s_notif_count - i - 1));
            s_notif_count--;
            break;
        }
    }
    rebuild_notif_list();
}

static void on_notif_clear_all(lv_event_t *e)
{
    s_notif_count = 0;
    if (s_cbs.on_notif_ack) s_cbs.on_notif_ack(0, "clear_all");
    rebuild_notif_list();
}

static void rebuild_notif_list(void)
{
    lv_obj_clean(s_notif_list);
    lv_label_set_text_fmt(s_lbl_notif_count, "%d unread", s_notif_count);

    if (s_notif_count == 0) {
        lv_obj_clear_flag(s_lbl_notif_empty, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_add_flag(s_lbl_notif_empty, LV_OBJ_FLAG_HIDDEN);

    for (int i = 0; i < s_notif_count; i++) {
        notif_item_t *n = &s_notifs[i];
        lv_obj_t *card = lv_obj_create(s_notif_list);
        lv_obj_add_style(card, &s_st_card, 0);
        lv_obj_set_size(card, 434, LV_SIZE_CONTENT);
        lv_obj_set_style_pad_all(card, 12, 0);
        lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(card, on_notif_card_click, LV_EVENT_CLICKED, (void *)(uintptr_t)n->id);

        lv_color_t accent = (n->urgency >= 2) ? COL_ROSE : ((n->urgency == 1) ? COL_CYAN : COL_MINT);

        lv_obj_t *dot = lv_obj_create(card);
        lv_obj_remove_style_all(dot);
        lv_obj_set_size(dot, 8, 8);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(dot, accent, 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_align(dot, LV_ALIGN_TOP_LEFT, 0, 5);

        lv_obj_t *hdr = lv_label_create(card);
        lv_label_set_text_fmt(hdr, "%s  %s", n->app, n->time_str);
        lv_obj_set_style_text_font(hdr, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(hdr, accent, 0);
        lv_obj_align(hdr, LV_ALIGN_TOP_LEFT, 14, 0);

        lv_obj_t *ttl = lv_label_create(card);
        lv_label_set_text(ttl, n->title);
        lv_obj_set_width(ttl, 404);
        lv_label_set_long_mode(ttl, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_font(ttl, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(ttl, COL_TEXT_HI, 0);
        lv_obj_align(ttl, LV_ALIGN_TOP_LEFT, 0, 20);

        if (n->body[0] != '\0') {
            lv_obj_t *bdy = lv_label_create(card);
            lv_label_set_text(bdy, n->body);
            lv_obj_set_width(bdy, 404);
            lv_label_set_long_mode(bdy, LV_LABEL_LONG_WRAP);
            lv_obj_set_style_text_font(bdy, &lv_font_montserrat_14, 0);
            lv_obj_set_style_text_color(bdy, COL_TEXT_MID, 0);
            lv_obj_align(bdy, LV_ALIGN_TOP_LEFT, 0, 42);
        }
    }
}

static void build_notif_screen(lv_obj_t *parent)
{
    lv_obj_t *hdr = lv_obj_create(parent);
    lv_obj_remove_style_all(hdr);
    lv_obj_set_size(hdr, 444, 42);
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 4);

    lv_obj_t *title = lv_label_create(hdr);
    lv_label_set_text(title, "Notifications");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_22, 0);
    lv_obj_set_style_text_color(title, COL_TEXT_HI, 0);
    lv_obj_align(title, LV_ALIGN_LEFT_MID, 4, 0);

    s_lbl_notif_count = lv_label_create(hdr);
    lv_label_set_text(s_lbl_notif_count, "0 unread");
    lv_obj_set_style_text_font(s_lbl_notif_count, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_notif_count, COL_CYAN, 0);
    lv_obj_align(s_lbl_notif_count, LV_ALIGN_LEFT_MID, 168, 2);

    lv_obj_t *clr = lv_button_create(hdr);
    lv_obj_add_style(clr, &s_st_pill, 0);
    lv_obj_set_size(clr, 92, 34);
    lv_obj_align(clr, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_add_event_cb(clr, on_notif_clear_all, LV_EVENT_CLICKED, NULL);

    lv_obj_t *cl = lv_label_create(clr);
    lv_label_set_text(cl, "Clear All");
    lv_obj_set_style_text_font(cl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(cl, COL_TEXT_HI, 0);
    lv_obj_center(cl);

    s_notif_list = lv_obj_create(parent);
    lv_obj_remove_style_all(s_notif_list);
    lv_obj_set_size(s_notif_list, 448, 310);
    lv_obj_align(s_notif_list, LV_ALIGN_TOP_MID, 0, 52);
    lv_obj_set_flex_flow(s_notif_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_notif_list, 10, 0);
    lv_obj_set_style_pad_all(s_notif_list, 4, 0);
    lv_obj_add_flag(s_notif_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s_notif_list, LV_DIR_VER);

    s_lbl_notif_empty = lv_label_create(parent);
    lv_label_set_text(s_lbl_notif_empty, "All caught up\nDesktop alerts will appear here");
    lv_obj_set_style_text_align(s_lbl_notif_empty, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_lbl_notif_empty, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_notif_empty, COL_TEXT_DIM, 0);
    lv_obj_align(s_lbl_notif_empty, LV_ALIGN_CENTER, 0, 12);
}

/* ==================== Screen 2: Voice AI & Remote Tasks ==================== */
static void update_asst_pills(void)
{
    for (int i = 0; i < 4; i++) {
        if (i == s_asst_idx) {
            lv_obj_set_style_bg_color(s_asst_btns[i], COL_VIOLET, 0);
            lv_obj_set_style_bg_opa(s_asst_btns[i], LV_OPA_40, 0);
            lv_obj_set_style_border_color(s_asst_btns[i], COL_VIOLET, 0);
            lv_obj_set_style_border_opa(s_asst_btns[i], LV_OPA_90, 0);
        } else {
            lv_obj_set_style_bg_color(s_asst_btns[i], COL_GLASS_LIGHT, 0);
            lv_obj_set_style_bg_opa(s_asst_btns[i], LV_OPA_60, 0);
            lv_obj_set_style_border_color(s_asst_btns[i], COL_GLASS_RIM, 0);
            lv_obj_set_style_border_opa(s_asst_btns[i], LV_OPA_20, 0);
        }
    }
}

static void on_asst_click(lv_event_t *e)
{
    s_asst_idx = (int)(intptr_t)lv_event_get_user_data(e);
    update_asst_pills();
}

static void apply_orb_visual(nezu_ai_state_t st)
{
    lv_color_t col = COL_CYAN;
    const char *txt = "Tap to Speak";
    switch (st) {
    case NEZU_AI_LISTENING: col = COL_CYAN;   txt = "Listening..."; break;
    case NEZU_AI_THINKING:  col = COL_VIOLET; txt = "Thinking...";  break;
    case NEZU_AI_SPEAKING:  col = COL_MINT;   txt = "Speaking...";  break;
    case NEZU_AI_ERROR:     col = COL_ROSE;   txt = "Link / Error"; break;
    default:                col = COL_CYAN;   txt = "Tap to Speak"; break;
    }
    lv_obj_set_style_border_color(s_voice_orb, col, 0);
    lv_obj_set_style_shadow_color(s_voice_orb, col, 0);
    lv_obj_set_style_border_color(s_voice_ring, col, 0);
    lv_label_set_text(s_lbl_voice_state, txt);
    lv_obj_set_style_text_color(s_lbl_voice_state, col, 0);
}

static void on_voice_orb_click(lv_event_t *e)
{
    if (s_ai_state == NEZU_AI_LISTENING) {
        s_ai_state = NEZU_AI_THINKING;
        apply_orb_visual(s_ai_state);
        if (s_cbs.on_voice_ctrl) s_cbs.on_voice_ctrl("stop", s_asst_ids[s_asst_idx]);
    } else {
        s_ai_state = NEZU_AI_LISTENING;
        apply_orb_visual(s_ai_state);
        lv_label_set_text(s_lbl_voice_text, "Streaming dual-mic audio to PC...");
        if (s_cbs.on_voice_ctrl) s_cbs.on_voice_ctrl("start", s_asst_ids[s_asst_idx]);
    }
}

static void on_task_click(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    s_ai_state = NEZU_AI_THINKING;
    apply_orb_visual(s_ai_state);
    lv_label_set_text_fmt(s_lbl_voice_text, "Running '%s' via %s...",
                          s_task_labels[idx], s_asst_labels[s_asst_idx]);
    if (s_cbs.on_task_run) s_cbs.on_task_run(s_task_ids[idx], s_asst_ids[s_asst_idx]);
}

static void build_voice_screen(lv_obj_t *parent)
{
    /* Assistant selector row */
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, 444, 40);
    lv_obj_align(row, LV_ALIGN_TOP_MID, 0, 4);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    for (int i = 0; i < 4; i++) {
        lv_obj_t *b = lv_button_create(row);
        lv_obj_add_style(b, &s_st_pill, 0);
        lv_obj_set_size(b, 104, 34);
        lv_obj_add_event_cb(b, on_asst_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, s_asst_labels[i]);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(l, COL_TEXT_HI, 0);
        lv_obj_center(l);
        s_asst_btns[i] = b;
    }
    update_asst_pills();

    /* Outer pulsing ring + Liquid Glass Voice Orb */
    s_voice_ring = lv_obj_create(parent);
    lv_obj_remove_style_all(s_voice_ring);
    lv_obj_set_size(s_voice_ring, 124, 124);
    lv_obj_align(s_voice_ring, LV_ALIGN_TOP_MID, 0, 52);
    lv_obj_set_style_radius(s_voice_ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_color(s_voice_ring, COL_CYAN, 0);
    lv_obj_set_style_border_opa(s_voice_ring, LV_OPA_40, 0);
    lv_obj_set_style_border_width(s_voice_ring, 2, 0);
    lv_obj_clear_flag(s_voice_ring, LV_OBJ_FLAG_CLICKABLE);

    s_voice_orb = lv_button_create(parent);
    lv_obj_add_style(s_voice_orb, &s_st_pill, 0);
    lv_obj_set_size(s_voice_orb, 104, 104);
    lv_obj_align(s_voice_orb, LV_ALIGN_TOP_MID, 0, 62);
    lv_obj_set_style_bg_color(s_voice_orb, COL_GLASS_FILL, 0);
    lv_obj_set_style_bg_opa(s_voice_orb, LV_OPA_90, 0);
    lv_obj_set_style_border_color(s_voice_orb, COL_CYAN, 0);
    lv_obj_set_style_border_width(s_voice_orb, 2, 0);
    lv_obj_set_style_shadow_color(s_voice_orb, COL_CYAN, 0);
    lv_obj_set_style_shadow_width(s_voice_orb, 26, 0);
    lv_obj_set_style_shadow_opa(s_voice_orb, LV_OPA_50, 0);
    lv_obj_add_event_cb(s_voice_orb, on_voice_orb_click, LV_EVENT_CLICKED, NULL);

    lv_obj_t *mic_ico = lv_label_create(s_voice_orb);
    lv_label_set_text(mic_ico, LV_SYMBOL_AUDIO);
    lv_obj_set_style_text_font(mic_ico, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(mic_ico, COL_TEXT_HI, 0);
    lv_obj_center(mic_ico);

    s_lbl_voice_state = lv_label_create(parent);
    lv_label_set_text(s_lbl_voice_state, "Tap to Speak");
    lv_obj_set_style_text_font(s_lbl_voice_state, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_voice_state, COL_CYAN, 0);
    lv_obj_align(s_lbl_voice_state, LV_ALIGN_TOP_MID, 0, 174);

    /* Transcript / Reply glass card */
    lv_obj_t *reply_card = lv_obj_create(parent);
    lv_obj_add_style(reply_card, &s_st_card, 0);
    lv_obj_set_size(reply_card, 444, 92);
    lv_obj_align(reply_card, LV_ALIGN_TOP_MID, 0, 198);

    s_lbl_voice_text = lv_label_create(reply_card);
    lv_label_set_text(s_lbl_voice_text, "Pick an assistant and tap the orb or a quick task below.");
    lv_obj_set_width(s_lbl_voice_text, 412);
    lv_label_set_long_mode(s_lbl_voice_text, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_lbl_voice_text, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_voice_text, COL_TEXT_MID, 0);
    lv_obj_align(s_lbl_voice_text, LV_ALIGN_TOP_LEFT, 0, 0);

    /* 4 Quick Remote Task chips */
    lv_obj_t *trow = lv_obj_create(parent);
    lv_obj_remove_style_all(trow);
    lv_obj_set_size(trow, 444, 64);
    lv_obj_align(trow, LV_ALIGN_BOTTOM_MID, 0, -4);
    lv_obj_set_flex_flow(trow, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(trow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_SPACE_BETWEEN);

    for (int i = 0; i < NEZU_MAX_TASKS; i++) {
        lv_obj_t *tb = lv_button_create(trow);
        lv_obj_add_style(tb, &s_st_btn, 0);
        lv_obj_add_style(tb, &s_st_btn_pressed, LV_STATE_PRESSED);
        lv_obj_set_size(tb, 105, 44);
        lv_obj_add_event_cb(tb, on_task_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        lv_obj_t *tl = lv_label_create(tb);
        lv_label_set_text(tl, s_task_labels[i]);
        lv_obj_set_style_text_font(tl, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(tl, COL_TEXT_HI, 0);
        lv_obj_center(tl);
        s_task_btns[i] = tb;
        s_task_lbls[i] = tl;
    }
}

/* ==================== Screen 3: Settings & Power Telemetry ==================== */
static void on_bright_changed(lv_event_t *e)
{
    s_brightness = (int)lv_slider_get_value(s_slider_bright);
    s_dimmed = false;
    lv_label_set_text_fmt(s_lbl_bright_val, "%d%%", s_brightness);
    if (s_cbs.on_brightness_changed) s_cbs.on_brightness_changed(s_brightness);
}

static void on_dev_vol_changed(lv_event_t *e)
{
    int v = (int)lv_slider_get_value(s_slider_dev_vol);
    lv_label_set_text_fmt(s_lbl_dev_vol_val, "%d%%", v);
    if (s_cbs.on_device_vol_changed) s_cbs.on_device_vol_changed(v);
}

static void on_wifi_toggle(lv_event_t *e)
{
    bool next = !nezu_transport_is_wifi_enabled();
    if (s_cbs.on_wifi_toggled) s_cbs.on_wifi_toggled(next);
    lv_label_set_text(s_lbl_wifi, next ? "Wi-Fi: ON" : "Wi-Fi: OFF");
    lv_obj_set_style_border_color(s_btn_wifi, next ? COL_CYAN : COL_GLASS_RIM, 0);
}

static void on_dim_click(lv_event_t *e)
{
    s_dimmed = !s_dimmed;
    if (s_cbs.on_brightness_changed) {
        s_cbs.on_brightness_changed(s_dimmed ? 8 : s_brightness);
    }
}

static void on_reboot_click(lv_event_t *e)
{
    if (s_cbs.on_reboot) s_cbs.on_reboot();
}

static void build_settings_screen(lv_obj_t *parent)
{
    /* Display Brightness + Device Volume Card */
    lv_obj_t *sliders = lv_obj_create(parent);
    lv_obj_add_style(sliders, &s_st_card, 0);
    lv_obj_set_size(sliders, 444, 140);
    lv_obj_align(sliders, LV_ALIGN_TOP_MID, 0, 6);
    lv_obj_clear_flag(sliders, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *lb1 = lv_label_create(sliders);
    lv_label_set_text(lb1, "AMOLED Brightness");
    lv_obj_set_style_text_font(lb1, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lb1, COL_TEXT_HI, 0);
    lv_obj_align(lb1, LV_ALIGN_TOP_LEFT, 0, 0);

    s_lbl_bright_val = lv_label_create(sliders);
    lv_label_set_text(s_lbl_bright_val, "80%");
    lv_obj_set_style_text_font(s_lbl_bright_val, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_bright_val, COL_CYAN, 0);
    lv_obj_align(s_lbl_bright_val, LV_ALIGN_TOP_RIGHT, 0, 0);

    s_slider_bright = lv_slider_create(sliders);
    lv_slider_set_range(s_slider_bright, 10, 100);
    lv_slider_set_value(s_slider_bright, s_brightness, LV_ANIM_OFF);
    lv_obj_set_size(s_slider_bright, 408, 12);
    lv_obj_align(s_slider_bright, LV_ALIGN_TOP_MID, 0, 28);
    lv_obj_set_style_bg_color(s_slider_bright, COL_GLASS_LIGHT, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_slider_bright, COL_CYAN, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_slider_bright, COL_TEXT_HI, LV_PART_KNOB);
    lv_obj_set_style_pad_all(s_slider_bright, 5, LV_PART_KNOB);
    lv_obj_add_event_cb(s_slider_bright, on_bright_changed, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t *lb2 = lv_label_create(sliders);
    lv_label_set_text(lb2, "Speaker Volume (ES8311)");
    lv_obj_set_style_text_font(lb2, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lb2, COL_TEXT_HI, 0);
    lv_obj_align(lb2, LV_ALIGN_TOP_LEFT, 0, 62);

    s_lbl_dev_vol_val = lv_label_create(sliders);
    lv_label_set_text(s_lbl_dev_vol_val, "70%");
    lv_obj_set_style_text_font(s_lbl_dev_vol_val, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_dev_vol_val, COL_VIOLET, 0);
    lv_obj_align(s_lbl_dev_vol_val, LV_ALIGN_TOP_RIGHT, 0, 62);

    s_slider_dev_vol = lv_slider_create(sliders);
    lv_slider_set_range(s_slider_dev_vol, 0, 100);
    lv_slider_set_value(s_slider_dev_vol, 70, LV_ANIM_OFF);
    lv_obj_set_size(s_slider_dev_vol, 408, 12);
    lv_obj_align(s_slider_dev_vol, LV_ALIGN_TOP_MID, 0, 90);
    lv_obj_set_style_bg_color(s_slider_dev_vol, COL_GLASS_LIGHT, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_slider_dev_vol, COL_VIOLET, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_slider_dev_vol, COL_TEXT_HI, LV_PART_KNOB);
    lv_obj_set_style_pad_all(s_slider_dev_vol, 5, LV_PART_KNOB);
    lv_obj_add_event_cb(s_slider_dev_vol, on_dev_vol_changed, LV_EVENT_VALUE_CHANGED, NULL);

    /* Battery & Power Status Card (AXP2101) */
    lv_obj_t *pwr = lv_obj_create(parent);
    lv_obj_add_style(pwr, &s_st_card, 0);
    lv_obj_set_size(pwr, 444, 128);
    lv_obj_align(pwr, LV_ALIGN_TOP_MID, 0, 156);
    lv_obj_clear_flag(pwr, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *pttl = lv_label_create(pwr);
    lv_label_set_text(pttl, "Battery & Power (AXP2101)");
    lv_obj_set_style_text_font(pttl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(pttl, COL_TEXT_MID, 0);
    lv_obj_align(pttl, LV_ALIGN_TOP_LEFT, 0, 0);

    s_lbl_pwr_status = lv_label_create(pwr);
    lv_label_set_text(s_lbl_pwr_status, "USB Power");
    lv_obj_set_style_text_font(s_lbl_pwr_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_pwr_status, COL_MINT, 0);
    lv_obj_align(s_lbl_pwr_status, LV_ALIGN_TOP_RIGHT, 0, 0);

    s_lbl_bat_pct = lv_label_create(pwr);
    lv_label_set_text(s_lbl_bat_pct, "--%");
    lv_obj_set_style_text_font(s_lbl_bat_pct, &lv_font_montserrat_36, 0);
    lv_obj_set_style_text_color(s_lbl_bat_pct, COL_TEXT_HI, 0);
    lv_obj_align(s_lbl_bat_pct, LV_ALIGN_LEFT_MID, 0, 6);

    s_lbl_bat_mv = lv_label_create(pwr);
    lv_label_set_text(s_lbl_bat_mv, "VBAT -- mV  |  VBUS -- mV");
    lv_obj_set_style_text_font(s_lbl_bat_mv, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_bat_mv, COL_TEXT_MID, 0);
    lv_obj_align(s_lbl_bat_mv, LV_ALIGN_RIGHT_MID, 0, 8);

    s_bar_bat = lv_bar_create(pwr);
    lv_bar_set_range(s_bar_bat, 0, 100);
    lv_bar_set_value(s_bar_bat, 0, LV_ANIM_OFF);
    lv_obj_set_size(s_bar_bat, 412, 10);
    lv_obj_align(s_bar_bat, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(s_bar_bat, COL_GLASS_LIGHT, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bar_bat, COL_MINT, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_bar_bat, 5, LV_PART_MAIN);
    lv_obj_set_style_radius(s_bar_bat, 5, LV_PART_INDICATOR);

    /* System Action Row */
    lv_obj_t *srow = lv_obj_create(parent);
    lv_obj_remove_style_all(srow);
    lv_obj_set_size(srow, 444, 58);
    lv_obj_align(srow, LV_ALIGN_BOTTOM_MID, 0, -4);
    lv_obj_set_flex_flow(srow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(srow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    s_btn_wifi = lv_button_create(srow);
    lv_obj_add_style(s_btn_wifi, &s_st_btn, 0);
    lv_obj_set_size(s_btn_wifi, 140, 48);
    lv_obj_add_event_cb(s_btn_wifi, on_wifi_toggle, LV_EVENT_CLICKED, NULL);
    s_lbl_wifi = lv_label_create(s_btn_wifi);
    lv_label_set_text(s_lbl_wifi, nezu_transport_is_wifi_enabled() ? "Wi-Fi: ON" : "Wi-Fi: OFF");
    lv_obj_set_style_text_font(s_lbl_wifi, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_wifi, COL_TEXT_HI, 0);
    lv_obj_center(s_lbl_wifi);

    lv_obj_t *b_dim = lv_button_create(srow);
    lv_obj_add_style(b_dim, &s_st_btn, 0);
    lv_obj_set_size(b_dim, 140, 48);
    lv_obj_add_event_cb(b_dim, on_dim_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ld = lv_label_create(b_dim);
    lv_label_set_text(ld, "Dim Screen");
    lv_obj_set_style_text_font(ld, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(ld, COL_TEXT_HI, 0);
    lv_obj_center(ld);

    lv_obj_t *b_reb = lv_button_create(srow);
    lv_obj_add_style(b_reb, &s_st_btn, 0);
    lv_obj_set_size(b_reb, 140, 48);
    lv_obj_set_style_border_color(b_reb, COL_ROSE, 0);
    lv_obj_add_event_cb(b_reb, on_reboot_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lr = lv_label_create(b_reb);
    lv_label_set_text(lr, "Reboot");
    lv_obj_set_style_text_font(lr, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lr, COL_ROSE, 0);
    lv_obj_center(lr);
}

/* ==================== Animation Timer (30 Hz) ==================== */
static void anim_timer_cb(lv_timer_t *t)
{
    /* Smooth spectrum bar decay + rise */
    for (int i = 0; i < NEZU_SPECTRUM_BARS; i++) {
        uint8_t tgt = s_spec_target[i];
        if (tgt > s_spec_cur[i]) {
            s_spec_cur[i] = (uint8_t)((s_spec_cur[i] + tgt * 3) / 4);
        } else if (s_spec_cur[i] > 6) {
            s_spec_cur[i] = (uint8_t)(s_spec_cur[i] - 5);
        } else {
            s_spec_cur[i] = 4;
        }
        int h = 8 + (s_spec_cur[i] * 82) / 255;
        lv_obj_set_height(s_spec_bars[i], h);
    }

    /* Voice orb pulse ring when active */
    if (s_ai_state == NEZU_AI_LISTENING || s_ai_state == NEZU_AI_THINKING || s_ai_state == NEZU_AI_SPEAKING) {
        s_orb_pulse = (s_orb_pulse + 4) % 40;
        int sz = 114 + (s_orb_pulse < 20 ? s_orb_pulse : (40 - s_orb_pulse));
        lv_obj_set_size(s_voice_ring, sz, sz);
        lv_obj_align(s_voice_ring, LV_ALIGN_TOP_MID, 0, 52 + (124 - sz) / 2);
        lv_obj_set_style_border_opa(s_voice_ring, LV_OPA_70, 0);
    } else {
        lv_obj_set_size(s_voice_ring, 116, 116);
        lv_obj_align(s_voice_ring, LV_ALIGN_TOP_MID, 0, 56);
        lv_obj_set_style_border_opa(s_voice_ring, LV_OPA_20, 0);
    }
}

void nezu_ui_init(const nezu_ui_callbacks_t *cbs)
{
    if (cbs) s_cbs = *cbs;

    bsp_display_lock(-1);
    init_styles();

    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, COL_BG_VOID, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    /* Ambient glowing aurora blobs behind glass cards */
    add_aurora_orb(scr, -40, -20, 220, COL_CYAN, LV_OPA_20);
    add_aurora_orb(scr, 280, 120, 240, COL_VIOLET, LV_OPA_20);
    add_aurora_orb(scr, 40, 310, 200, COL_MINT, LV_OPA_10);

    /* Top Status Bar */
    s_lbl_clock = lv_label_create(scr);
    lv_label_set_text(s_lbl_clock, "--:--");
    lv_obj_set_style_text_font(s_lbl_clock, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_clock, COL_TEXT_HI, 0);
    lv_obj_align(s_lbl_clock, LV_ALIGN_TOP_LEFT, 20, 12);

    s_pill_link = lv_obj_create(scr);
    lv_obj_add_style(s_pill_link, &s_st_pill, 0);
    lv_obj_set_size(s_pill_link, 96, 26);
    lv_obj_align(s_pill_link, LV_ALIGN_TOP_MID, 0, 10);
    lv_obj_clear_flag(s_pill_link, LV_OBJ_FLAG_SCROLLABLE);

    s_lbl_link = lv_label_create(s_pill_link);
    lv_label_set_text(s_lbl_link, "OFFLINE");
    lv_obj_set_style_text_font(s_lbl_link, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_lbl_link, COL_TEXT_MID, 0);
    lv_obj_center(s_lbl_link);

    s_lbl_bat_top = lv_label_create(scr);
    lv_label_set_text(s_lbl_bat_top, "--%");
    lv_obj_set_style_text_font(s_lbl_bat_top, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_bat_top, COL_MINT, 0);
    lv_obj_align(s_lbl_bat_top, LV_ALIGN_TOP_RIGHT, -20, 12);

    /* 4-Screen Horizontal Swipeable Tileview */
    s_tileview = lv_tileview_create(scr);
    lv_obj_set_size(s_tileview, 480, 368);
    lv_obj_set_pos(s_tileview, 0, 44);
    lv_obj_set_style_bg_opa(s_tileview, LV_OPA_TRANSP, 0);
    lv_obj_set_scrollbar_mode(s_tileview, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_event_cb(s_tileview, on_tile_changed, LV_EVENT_VALUE_CHANGED, NULL);

    for (int i = 0; i < 4; i++) {
        s_tiles[i] = lv_tileview_add_tile(s_tileview, i, 0, LV_DIR_HOR);
        lv_obj_set_style_bg_opa(s_tiles[i], LV_OPA_TRANSP, 0);
        lv_obj_clear_flag(s_tiles[i], LV_OBJ_FLAG_SCROLLABLE);
    }

    build_audio_screen(s_tiles[0]);
    build_notif_screen(s_tiles[1]);
    build_voice_screen(s_tiles[2]);
    build_settings_screen(s_tiles[3]);

    /* Floating Liquid Glass Bottom Dock */
    lv_obj_t *dock = lv_obj_create(scr);
    lv_obj_add_style(dock, &s_st_pill, 0);
    lv_obj_set_size(dock, 412, 50);
    lv_obj_align(dock, LV_ALIGN_BOTTOM_MID, 0, -10);
    lv_obj_set_style_pad_hor(dock, 8, 0);
    lv_obj_set_style_pad_ver(dock, 4, 0);
    lv_obj_set_flex_flow(dock, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(dock, LV_FLEX_ALIGN_SPACE_AROUND, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(dock, LV_OBJ_FLAG_SCROLLABLE);

    const char *dock_names[4] = { "Audio", "Alerts", "Voice", "Prefs" };
    for (int i = 0; i < 4; i++) {
        lv_obj_t *db = lv_button_create(dock);
        lv_obj_remove_style_all(db);
        lv_obj_set_size(db, 90, 38);
        lv_obj_set_style_radius(db, LV_RADIUS_CIRCLE, 0);
        lv_obj_add_event_cb(db, on_dock_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        lv_obj_t *dl = lv_label_create(db);
        lv_label_set_text(dl, dock_names[i]);
        lv_obj_set_style_text_font(dl, &lv_font_montserrat_14, 0);
        lv_obj_center(dl);

        s_dock_btns[i] = db;
        s_dock_lbls[i] = dl;
    }
    update_dock_highlight(0);

    lv_timer_create(anim_timer_cb, 33, NULL);
    bsp_display_unlock();
}

void nezu_ui_set_clock_and_link(const char *hhmm, nezu_link_mode_t link)
{
    bsp_display_lock(-1);
    if (hhmm && hhmm[0]) {
        lv_label_set_text(s_lbl_clock, hhmm);
    }
    switch (link) {
    case NEZU_LINK_USB:
        lv_label_set_text(s_lbl_link, "USB-C");
        lv_obj_set_style_text_color(s_lbl_link, COL_CYAN, 0);
        lv_obj_set_style_border_color(s_pill_link, COL_CYAN, 0);
        break;
    case NEZU_LINK_WIFI:
        lv_label_set_text(s_lbl_link, "WI-FI");
        lv_obj_set_style_text_color(s_lbl_link, COL_MINT, 0);
        lv_obj_set_style_border_color(s_pill_link, COL_MINT, 0);
        break;
    default:
        lv_label_set_text(s_lbl_link, "OFFLINE");
        lv_obj_set_style_text_color(s_lbl_link, COL_TEXT_DIM, 0);
        lv_obj_set_style_border_color(s_pill_link, COL_GLASS_RIM, 0);
        break;
    }
    bsp_display_unlock();
}

void nezu_ui_set_power(const nezu_power_info_t *pwr)
{
    if (!pwr) return;
    bsp_display_lock(-1);
    if (!pwr->present) {
        lv_label_set_text(s_lbl_bat_top, "USB");
        lv_label_set_text(s_lbl_bat_pct, "USB");
        lv_label_set_text(s_lbl_pwr_status, "PMU N/A");
    } else if (!pwr->bat_connected) {
        lv_label_set_text(s_lbl_bat_top, "USB");
        lv_label_set_text(s_lbl_bat_pct, "AC");
        lv_label_set_text(s_lbl_pwr_status, "USB Only (No Bat)");
        lv_obj_set_style_text_color(s_lbl_pwr_status, COL_CYAN, 0);
        lv_bar_set_value(s_bar_bat, 100, LV_ANIM_OFF);
    } else {
        lv_label_set_text_fmt(s_lbl_bat_top, "%s%u%%", pwr->charging ? "+" : "", pwr->bat_percent);
        lv_label_set_text_fmt(s_lbl_bat_pct, "%u%%", pwr->bat_percent);
        lv_bar_set_value(s_bar_bat, pwr->bat_percent, LV_ANIM_ON);
        if (pwr->charging) {
            lv_label_set_text(s_lbl_pwr_status, "Charging (USB)");
            lv_obj_set_style_text_color(s_lbl_pwr_status, COL_MINT, 0);
        } else if (pwr->vbus_connected) {
            lv_label_set_text(s_lbl_pwr_status, "Full / USB");
            lv_obj_set_style_text_color(s_lbl_pwr_status, COL_CYAN, 0);
        } else {
            lv_label_set_text(s_lbl_pwr_status, "On Battery");
            lv_obj_set_style_text_color(s_lbl_pwr_status,
                                        pwr->bat_percent < 20 ? COL_ROSE : COL_AMBER, 0);
        }
    }
    lv_label_set_text_fmt(s_lbl_bat_mv, "VBAT %umV  |  VBUS %umV", pwr->bat_mv, pwr->vbus_mv);
    bsp_display_unlock();
}

void nezu_ui_set_audio_meta(const char *title, const char *artist, const char *app,
                            bool playing, int vol, bool muted)
{
    bsp_display_lock(-1);
    if (app && app[0]) lv_label_set_text(s_lbl_audio_app, app);
    if (title) lv_label_set_text(s_lbl_audio_title, title[0] ? title : "Nothing Playing");
    if (artist) lv_label_set_text(s_lbl_audio_artist, artist);
    s_audio_playing = playing;
    s_audio_muted = muted;
    lv_label_set_text(s_lbl_play_icon, playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    if (vol >= 0 && vol <= 100) {
        s_updating_pc_vol = true;
        lv_slider_set_value(s_slider_pc_vol, vol, LV_ANIM_ON);
        lv_label_set_text_fmt(s_lbl_pc_vol, muted ? "MUTE" : "%d%%", vol);
        s_updating_pc_vol = false;
    }
    bsp_display_unlock();
}

void nezu_ui_set_spectrum(const uint8_t bars[NEZU_SPECTRUM_BARS])
{
    memcpy(s_spec_target, bars, NEZU_SPECTRUM_BARS);
}

void nezu_ui_push_notif(uint32_t id, const char *app, const char *title,
                        const char *body, const char *time_str, int urgency)
{
    bsp_display_lock(-1);
    /* Shift right to insert newest at top */
    if (s_notif_count >= NEZU_MAX_NOTIFS) {
        s_notif_count = NEZU_MAX_NOTIFS - 1;
    }
    if (s_notif_count > 0) {
        memmove(&s_notifs[1], &s_notifs[0], sizeof(notif_item_t) * s_notif_count);
    }
    notif_item_t *n = &s_notifs[0];
    memset(n, 0, sizeof(*n));
    n->id = id;
    n->urgency = urgency;
    if (app) strncpy(n->app, app, sizeof(n->app) - 1);
    if (title) strncpy(n->title, title, sizeof(n->title) - 1);
    if (body) strncpy(n->body, body, sizeof(n->body) - 1);
    if (time_str) strncpy(n->time_str, time_str, sizeof(n->time_str) - 1);
    s_notif_count++;
    rebuild_notif_list();
    bsp_display_unlock();
}

void nezu_ui_dismiss_notif(uint32_t id)
{
    bsp_display_lock(-1);
    if (id == 0) {
        s_notif_count = 0;
    } else {
        for (int i = 0; i < s_notif_count; i++) {
            if (s_notifs[i].id == id) {
                memmove(&s_notifs[i], &s_notifs[i + 1], sizeof(notif_item_t) * (s_notif_count - i - 1));
                s_notif_count--;
                break;
            }
        }
    }
    rebuild_notif_list();
    bsp_display_unlock();
}

void nezu_ui_set_ai_state(const char *assistant, nezu_ai_state_t state,
                          const char *transcript, const char *reply)
{
    bsp_display_lock(-1);
    if (assistant && assistant[0]) {
        for (int i = 0; i < 4; i++) {
            if (strcmp(assistant, s_asst_ids[i]) == 0) {
                s_asst_idx = i;
                update_asst_pills();
                break;
            }
        }
    }
    s_ai_state = state;
    apply_orb_visual(state);
    if (reply && reply[0]) {
        lv_label_set_text(s_lbl_voice_text, reply);
    } else if (transcript && transcript[0]) {
        lv_label_set_text_fmt(s_lbl_voice_text, "You: %s", transcript);
    }
    bsp_display_unlock();
}

void nezu_ui_set_tasks(const char *ids[NEZU_MAX_TASKS], const char *labels[NEZU_MAX_TASKS], int count)
{
    bsp_display_lock(-1);
    if (count > NEZU_MAX_TASKS) count = NEZU_MAX_TASKS;
    for (int i = 0; i < count; i++) {
        if (ids[i]) {
            strncpy(s_task_ids[i], ids[i], sizeof(s_task_ids[i]) - 1);
            s_task_ids[i][sizeof(s_task_ids[i]) - 1] = '\0';
        }
        if (labels[i]) {
            strncpy(s_task_labels[i], labels[i], sizeof(s_task_labels[i]) - 1);
            s_task_labels[i][sizeof(s_task_labels[i]) - 1] = '\0';
            lv_label_set_text(s_task_lbls[i], s_task_labels[i]);
        }
    }
    bsp_display_unlock();
}

bool nezu_ui_is_voice_listening(void)
{
    return s_ai_state == NEZU_AI_LISTENING;
}

const char *nezu_ui_active_assistant(void)
{
    return s_asst_ids[s_asst_idx];
}

int nezu_ui_get_brightness(void)
{
    return s_brightness;
}
