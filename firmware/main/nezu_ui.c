#include "nezu_ui.h"
#include <stdio.h>
#include <string.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "lvgl.h"

/* ============================================================================
 * Liquid Glass Visual System (AMOLED-tuned, ZERO runtime Gaussian shadows)
 * ============================================================================ */
#define COL_GLASS_TOP     lv_color_hex(0x284066)
#define COL_GLASS_BOT     lv_color_hex(0x0B1424)
#define COL_GLASS_BTN_TOP lv_color_hex(0x314E7A)
#define COL_GLASS_BTN_BOT lv_color_hex(0x14223B)
#define COL_GLASS_RIM     lv_color_hex(0xBDE4FF)
#define COL_SPECULAR      lv_color_hex(0xFFFFFF)
#define COL_CYAN          lv_color_hex(0x3CE8FF)
#define COL_VIOLET        lv_color_hex(0x9E7BFF)
#define COL_MINT          lv_color_hex(0x32F5C4)
#define COL_AMBER         lv_color_hex(0xFFC257)
#define COL_ROSE          lv_color_hex(0xFF5D8F)
#define COL_TEXT_HI       lv_color_hex(0xF6FAFF)
#define COL_TEXT_MID      lv_color_hex(0xA6C0DF)
#define COL_TEXT_DIM      lv_color_hex(0x6C84A6)

#define AI_TEXT_BUF_CAP   16384

/* Pre-rendered 480x480 RGB565 Liquid Glass refractive aurora backdrop in PSRAM */
static uint16_t *s_bg_pixels = NULL;
static lv_image_dsc_t s_bg_dsc;

static nezu_ui_callbacks_t s_cbs;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

/* Dirty flags for lock-free UI updates on the LVGL thread */
enum {
    DIRTY_CLOCK   = (1 << 0),
    DIRTY_POWER   = (1 << 1),
    DIRTY_AUDIO   = (1 << 2),
    DIRTY_NOTIFS  = (1 << 3),
    DIRTY_AI      = (1 << 4),
    DIRTY_CONVS   = (1 << 5),
};

typedef struct {
    uint32_t id;
    char app[24];
    char title[48];
    char body[104];
    char time_str[12];
    int urgency;
} notif_item_t;

/* Shared mailbox updated from USB/Wi-Fi/PMU tasks, consumed by LVGL 30Hz timer */
static volatile uint32_t s_dirty = 0;
static char s_mb_clock[16] = "--:--";
static nezu_link_mode_t s_mb_link = NEZU_LINK_OFFLINE;
static nezu_power_info_t s_mb_pwr;

static char s_mb_audio_title[96] = "Waiting for PC link...";
static char s_mb_audio_artist[96] = "Start nezu-daemon on your computer";
static char s_mb_audio_app[24] = "PC AUDIO";
static bool s_mb_audio_playing = false;
static bool s_mb_audio_muted = false;
static int s_mb_audio_vol = 60;

static uint8_t s_spec_target[NEZU_SPECTRUM_BARS];
static uint8_t s_spec_cur[NEZU_SPECTRUM_BARS];
static uint8_t s_spec_peak[NEZU_SPECTRUM_BARS];

static notif_item_t s_notifs[NEZU_MAX_NOTIFS];
static int s_notif_count = 0;

static char *s_ai_text_buf = NULL; /* 16 KB in PSRAM */
static size_t s_ai_text_len = 0;
static volatile nezu_ai_state_t s_ai_state = NEZU_AI_IDLE;
static int64_t s_rec_start_ms = 0;

static nezu_conv_item_t s_convs[NEZU_MAX_CONVS];
static int s_conv_count = 0;
static char s_active_conv_id[80] = "";
static char s_active_conv_title[64] = "+ New Conversation";

static const char *s_prov_ids[3] = { "claude", "codex", "antigravity" };
static const char *s_prov_labels[3] = { "Claude", "Codex", "Antigravity" };
static int s_prov_idx = 0;
static bool s_voice_mode = true;

/* Shared LVGL styles (ZERO shadow_width for 10x faster rendering!) */
static lv_style_t s_st_card;
static lv_style_t s_st_pill;
static lv_style_t s_st_btn;
static lv_style_t s_st_btn_press;
static lv_style_t s_st_btn_accent;

/* Core carousel & chrome */
static lv_obj_t *s_lbl_clock;
static lv_obj_t *s_pill_link;
static lv_obj_t *s_lbl_link;
static lv_obj_t *s_lbl_bat_top;
static lv_obj_t *s_tileview;
static lv_obj_t *s_tiles[4];
static lv_obj_t *s_dots[4];
static int s_active_tile = 0;

/* Screen 0: Audio & PC Control */
static lv_obj_t *s_lbl_audio_app;
static lv_obj_t *s_lbl_audio_title;
static lv_obj_t *s_lbl_audio_artist;
static lv_obj_t *s_spec_view;
static lv_obj_t *s_lbl_play_icon;
static lv_obj_t *s_btn_mute;
static lv_obj_t *s_lbl_mute;
static lv_obj_t *s_slider_pc_vol;
static lv_obj_t *s_lbl_pc_vol;
static bool s_updating_pc_vol = false;

/* Screen 1: Notifications */
static lv_obj_t *s_lbl_notif_count;
static lv_obj_t *s_notif_list;
static lv_obj_t *s_lbl_notif_empty;

/* Screen 2: AI Studio */
static lv_obj_t *s_prov_btns[3];
static lv_obj_t *s_btn_conv_pick;
static lv_obj_t *s_lbl_conv_pick;
static lv_obj_t *s_lbl_ai_badge;
static lv_obj_t *s_ai_scroll;
static lv_obj_t *s_lbl_ai_body;
static lv_obj_t *s_btn_voice;
static lv_obj_t *s_lbl_voice_btn;
static lv_obj_t *s_btn_vmode;
static lv_obj_t *s_lbl_vmode;
static lv_obj_t *s_btn_cancel;
static lv_obj_t *s_conv_modal;
static lv_obj_t *s_conv_modal_list;

/* Screen 3: PC Controls, Settings & Power */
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
static int s_brightness = 82;
static bool s_dimmed = false;

/* ============================================================================
 * Pre-rendered 480x480 Liquid Glass Refractive Wallpaper (runs ONCE at boot)
 * ============================================================================ */
static inline uint16_t rgb888_to_rgb565(int r, int g, int b)
{
    if (r > 255) r = 255;
    if (g > 255) g = 255;
    if (b > 255) b = 255;
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static void generate_liquid_glass_wallpaper(void)
{
    const int W = 480, H = 480;
    s_bg_pixels = (uint16_t *)heap_caps_malloc((size_t)W * H * sizeof(uint16_t),
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_bg_pixels) return;

    /* 3 overlapping smooth radial liquid-light caustics over deep obsidian sapphire */
    for (int y = 0; y < H; y++) {
        int dy1 = y - 82;
        int dy2 = y - 245;
        int dy3 = y - 418;
        int dy1s = dy1 * dy1;
        int dy2s = dy2 * dy2;
        int dy3s = dy3 * dy3;

        /* Subtle vertical glass depth gradient */
        int base_r = 5 + (y * 5) / H;
        int base_g = 9 + (y * 7) / H;
        int base_b = 20 + (y * 14) / H;

        uint16_t *row = s_bg_pixels + y * W;
        for (int x = 0; x < W; x++) {
            int dx1 = x - 96;
            int dx2 = x - 392;
            int dx3 = x - 160;

            /* Fast inverse-quadratic glow lobes (no sqrtf needed!) */
            int d1 = dx1 * dx1 + dy1s;
            int d2 = dx2 * dx2 + dy2s;
            int d3 = dx3 * dx3 + dy3s;

            int g1 = (d1 < 52000) ? ((52000 - d1) >> 9) : 0; /* Cyan top-left pool */
            int g2 = (d2 < 62000) ? ((62000 - d2) >> 9) : 0; /* Violet right pool */
            int g3 = (d3 < 46000) ? ((46000 - d3) >> 9) : 0; /* Aqua bottom pool */

            int r = base_r + ((g1 * 18 + g2 * 96 + g3 * 12) >> 7);
            int g = base_g + ((g1 * 135 + g2 * 48 + g3 * 118) >> 7);
            int b = base_b + ((g1 * 175 + g2 * 165 + g3 * 115) >> 7);

            /* Subtle diagonal refractive caustic ribbon */
            int diag = (x + y * 2) - 620;
            if (diag > -64 && diag < 64) {
                int c = (64 - (diag < 0 ? -diag : diag)) >> 3;
                r += c;
                g += c + (c >> 1);
                b += c * 2;
            }

            row[x] = rgb888_to_rgb565(r, g, b);
        }
    }

    memset(&s_bg_dsc, 0, sizeof(s_bg_dsc));
    s_bg_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_bg_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    s_bg_dsc.header.w = W;
    s_bg_dsc.header.h = H;
    s_bg_dsc.header.stride = W * 2;
    s_bg_dsc.data_size = (uint32_t)(W * H * 2);
    s_bg_dsc.data = (const uint8_t *)s_bg_pixels;
}

/* Add a crisp 1px top specular glass highlight inside any rounded glass container */
static void add_glass_specular_glint(lv_obj_t *card, int width_px)
{
    lv_obj_t *glint = lv_obj_create(card);
    lv_obj_remove_style_all(glint);
    lv_obj_set_size(glint, width_px, 1);
    lv_obj_align(glint, LV_ALIGN_TOP_MID, 0, -13);
    lv_obj_set_style_bg_color(glint, COL_SPECULAR, 0);
    lv_obj_set_style_bg_opa(glint, 160, 0);
    lv_obj_remove_flag(glint, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(glint, LV_OBJ_FLAG_IGNORE_LAYOUT);
}

static void init_styles(void)
{
    /* Liquid Glass Card: luminous vertical frosted gradient + specular rim + ZERO shadow blur */
    lv_style_init(&s_st_card);
    lv_style_set_bg_color(&s_st_card, COL_GLASS_TOP);
    lv_style_set_bg_grad_color(&s_st_card, COL_GLASS_BOT);
    lv_style_set_bg_grad_dir(&s_st_card, LV_GRAD_DIR_VER);
    lv_style_set_bg_opa(&s_st_card, 168);
    lv_style_set_border_color(&s_st_card, COL_GLASS_RIM);
    lv_style_set_border_opa(&s_st_card, 115);
    lv_style_set_border_width(&s_st_card, 1);
    lv_style_set_outline_color(&s_st_card, COL_SPECULAR);
    lv_style_set_outline_opa(&s_st_card, 28);
    lv_style_set_outline_width(&s_st_card, 1);
    lv_style_set_outline_pad(&s_st_card, 0);
    lv_style_set_radius(&s_st_card, 24);
    lv_style_set_shadow_width(&s_st_card, 0);
    lv_style_set_pad_all(&s_st_card, 14);

    /* Liquid Glass Capsule Pill */
    lv_style_init(&s_st_pill);
    lv_style_set_bg_color(&s_st_pill, COL_GLASS_BTN_TOP);
    lv_style_set_bg_grad_color(&s_st_pill, COL_GLASS_BTN_BOT);
    lv_style_set_bg_grad_dir(&s_st_pill, LV_GRAD_DIR_VER);
    lv_style_set_bg_opa(&s_st_pill, 185);
    lv_style_set_border_color(&s_st_pill, COL_GLASS_RIM);
    lv_style_set_border_opa(&s_st_pill, 130);
    lv_style_set_border_width(&s_st_pill, 1);
    lv_style_set_radius(&s_st_pill, LV_RADIUS_CIRCLE);
    lv_style_set_shadow_width(&s_st_pill, 0);

    /* Liquid Glass Tactile Button */
    lv_style_init(&s_st_btn);
    lv_style_set_bg_color(&s_st_btn, COL_GLASS_BTN_TOP);
    lv_style_set_bg_grad_color(&s_st_btn, COL_GLASS_BTN_BOT);
    lv_style_set_bg_grad_dir(&s_st_btn, LV_GRAD_DIR_VER);
    lv_style_set_bg_opa(&s_st_btn, 195);
    lv_style_set_border_color(&s_st_btn, COL_GLASS_RIM);
    lv_style_set_border_opa(&s_st_btn, 140);
    lv_style_set_border_width(&s_st_btn, 1);
    lv_style_set_radius(&s_st_btn, 18);
    lv_style_set_shadow_width(&s_st_btn, 0);

    /* Instant bright specular glass flare on press */
    lv_style_init(&s_st_btn_press);
    lv_style_set_bg_color(&s_st_btn_press, COL_CYAN);
    lv_style_set_bg_grad_color(&s_st_btn_press, lv_color_hex(0x1E6A9E));
    lv_style_set_bg_opa(&s_st_btn_press, 210);
    lv_style_set_border_color(&s_st_btn_press, COL_SPECULAR);
    lv_style_set_border_opa(&s_st_btn_press, LV_OPA_COVER);
    lv_style_set_border_width(&s_st_btn_press, 2);

    /* Accent Cyan Glass Pill */
    lv_style_init(&s_st_btn_accent);
    lv_style_set_bg_color(&s_st_btn_accent, lv_color_hex(0x1E6A8F));
    lv_style_set_bg_grad_color(&s_st_btn_accent, lv_color_hex(0x0E3254));
    lv_style_set_bg_grad_dir(&s_st_btn_accent, LV_GRAD_DIR_VER);
    lv_style_set_bg_opa(&s_st_btn_accent, 215);
    lv_style_set_border_color(&s_st_btn_accent, COL_CYAN);
    lv_style_set_border_opa(&s_st_btn_accent, 210);
    lv_style_set_border_width(&s_st_btn_accent, 1);
}

/* Prevent horizontal carousel swipe while dragging a slider! */
static void on_slider_press(lv_event_t *e)
{
    (void)e;
    if (s_tileview) lv_obj_remove_flag(s_tileview, LV_OBJ_FLAG_SCROLLABLE);
}

static void on_slider_release(lv_event_t *e)
{
    (void)e;
    if (s_tileview) lv_obj_add_flag(s_tileview, LV_OBJ_FLAG_SCROLLABLE);
}

static void attach_slider_swipe_guard(lv_obj_t *slider)
{
    lv_obj_add_event_cb(slider, on_slider_press, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(slider, on_slider_release, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(slider, on_slider_release, LV_EVENT_PRESS_LOST, NULL);
}

static void style_glass_slider(lv_obj_t *slider, lv_color_t accent)
{
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x1B2B47), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(slider, 200, LV_PART_MAIN);
    lv_obj_set_style_border_color(slider, COL_GLASS_RIM, LV_PART_MAIN);
    lv_obj_set_style_border_opa(slider, 70, LV_PART_MAIN);
    lv_obj_set_style_border_width(slider, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(slider, LV_RADIUS_CIRCLE, LV_PART_MAIN);

    lv_obj_set_style_bg_color(slider, accent, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(slider, 235, LV_PART_INDICATOR);
    lv_obj_set_style_radius(slider, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);

    lv_obj_set_style_bg_color(slider, COL_SPECULAR, LV_PART_KNOB);
    lv_obj_set_style_border_color(slider, accent, LV_PART_KNOB);
    lv_obj_set_style_border_width(slider, 2, LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, 7, LV_PART_KNOB);
    lv_obj_set_style_shadow_width(slider, 0, LV_PART_KNOB);
    lv_obj_set_ext_click_area(slider, 14);
    attach_slider_swipe_guard(slider);
}

/* ============================================================================
 * Carousel Pagination Dots (left/right swipe only!)
 * ============================================================================ */
static void update_carousel_dots(int idx)
{
    s_active_tile = idx;
    for (int i = 0; i < 4; i++) {
        if (i == idx) {
            lv_obj_set_size(s_dots[i], 28, 7);
            lv_obj_set_style_bg_color(s_dots[i], COL_CYAN, 0);
            lv_obj_set_style_bg_opa(s_dots[i], LV_OPA_COVER, 0);
        } else {
            lv_obj_set_size(s_dots[i], 7, 7);
            lv_obj_set_style_bg_color(s_dots[i], COL_GLASS_RIM, 0);
            lv_obj_set_style_bg_opa(s_dots[i], LV_OPA_40, 0);
        }
    }
}

static void on_tile_changed(lv_event_t *e)
{
    (void)e;
    lv_obj_t *act = lv_tileview_get_tile_active(s_tileview);
    for (int i = 0; i < 4; i++) {
        if (act == s_tiles[i]) {
            update_carousel_dots(i);
            /* Auto-refresh conversation list when swiping onto AI Studio */
            if (i == 2 && s_cbs.on_conv_list_req) {
                s_cbs.on_conv_list_req(s_prov_ids[s_prov_idx]);
            }
            break;
        }
    }
}

/* ============================================================================
 * Screen 0: Audio Overlay & Linked PC Controls (Custom <0.4ms Spectrum Draw!)
 * ============================================================================ */
static void spectrum_draw_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t coords;
    lv_obj_get_coords(obj, &coords);

    int inner_x = coords.x1 + 14;
    int inner_y = coords.y1 + 12;
    int inner_w = lv_area_get_width(&coords) - 28;
    int inner_h = lv_area_get_height(&coords) - 24;
    int slot_w = inner_w / NEZU_SPECTRUM_BARS;
    int bar_w = slot_w - 6;
    if (bar_w < 8) bar_w = 8;

    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.radius = 6;
    dsc.border_width = 0;
    dsc.shadow_width = 0;

    lv_draw_rect_dsc_t cap;
    lv_draw_rect_dsc_init(&cap);
    cap.radius = 2;
    cap.bg_color = COL_SPECULAR;
    cap.bg_opa = 210;

    for (int i = 0; i < NEZU_SPECTRUM_BARS; i++) {
        int h = 6 + ((int)s_spec_cur[i] * (inner_h - 8)) / 255;
        int x1 = inner_x + i * slot_w + 3;
        int x2 = x1 + bar_w - 1;
        int y2 = inner_y + inner_h - 1;
        int y1 = y2 - h;

        lv_color_t c = (i < 5) ? COL_CYAN : ((i < 11) ? COL_VIOLET : COL_MINT);
        dsc.bg_color = c;
        dsc.bg_grad.dir = LV_GRAD_DIR_VER;
        dsc.bg_grad.stops_count = 2;
        dsc.bg_grad.stops[0].color = COL_SPECULAR;
        dsc.bg_grad.stops[0].opa = 220;
        dsc.bg_grad.stops[0].frac = 0;
        dsc.bg_grad.stops[1].color = c;
        dsc.bg_grad.stops[1].opa = 185;
        dsc.bg_grad.stops[1].frac = 80;

        lv_area_t ba = { .x1 = x1, .y1 = y1, .x2 = x2, .y2 = y2 };
        lv_draw_rect(layer, &dsc, &ba);

        /* Floating luminous glass peak cap */
        int ph = 6 + ((int)s_spec_peak[i] * (inner_h - 8)) / 255;
        int py = y2 - ph - 4;
        if (py < inner_y) py = inner_y;
        lv_area_t pa = { .x1 = x1, .y1 = py, .x2 = x2, .y2 = py + 2 };
        lv_draw_rect(layer, &cap, &pa);
    }
}

static void on_media_btn(lv_event_t *e)
{
    const char *cmd = (const char *)lv_event_get_user_data(e);
    if (strcmp(cmd, "play_pause") == 0) {
        s_mb_audio_playing = !s_mb_audio_playing;
        lv_label_set_text(s_lbl_play_icon, s_mb_audio_playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    } else if (strcmp(cmd, "mute") == 0) {
        s_mb_audio_muted = !s_mb_audio_muted;
        lv_label_set_text(s_lbl_mute, s_mb_audio_muted ? "MUTED" : "MUTE");
        lv_obj_set_style_border_color(s_btn_mute, s_mb_audio_muted ? COL_ROSE : COL_GLASS_RIM, 0);
    }
    if (s_cbs.on_media_cmd) s_cbs.on_media_cmd(cmd, 0);
}

static void on_pc_vol_step(lv_event_t *e)
{
    int delta = (int)(intptr_t)lv_event_get_user_data(e);
    int v = (int)lv_slider_get_value(s_slider_pc_vol) + delta;
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    s_updating_pc_vol = true;
    lv_slider_set_value(s_slider_pc_vol, v, LV_ANIM_OFF);
    lv_label_set_text_fmt(s_lbl_pc_vol, "%d%%", v);
    s_updating_pc_vol = false;
    if (s_cbs.on_media_cmd) s_cbs.on_media_cmd("vol", v);
}

static void on_pc_vol_slider(lv_event_t *e)
{
    (void)e;
    if (s_updating_pc_vol) return;
    int v = (int)lv_slider_get_value(s_slider_pc_vol);
    lv_label_set_text_fmt(s_lbl_pc_vol, "%d%%", v);
    if (s_cbs.on_media_cmd) s_cbs.on_media_cmd("vol", v);
}

static void on_pc_cmd_btn(lv_event_t *e)
{
    const char *cmd = (const char *)lv_event_get_user_data(e);
    if (s_cbs.on_pc_cmd) s_cbs.on_pc_cmd(cmd);
}

static void build_audio_screen(lv_obj_t *parent)
{
    /* Now Playing Liquid Glass Card */
    lv_obj_t *card = lv_obj_create(parent);
    lv_obj_add_style(card, &s_st_card, 0);
    lv_obj_set_size(card, 444, 114);
    lv_obj_align(card, LV_ALIGN_TOP_MID, 0, 6);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    add_glass_specular_glint(card, 340);

    lv_obj_t *app_pill = lv_obj_create(card);
    lv_obj_add_style(app_pill, &s_st_pill, 0);
    lv_obj_set_size(app_pill, LV_SIZE_CONTENT, 24);
    lv_obj_set_style_pad_hor(app_pill, 12, 0);
    lv_obj_set_style_pad_ver(app_pill, 2, 0);
    lv_obj_align(app_pill, LV_ALIGN_TOP_LEFT, 0, -2);
    lv_obj_remove_flag(app_pill, LV_OBJ_FLAG_SCROLLABLE);

    s_lbl_audio_app = lv_label_create(app_pill);
    lv_label_set_text(s_lbl_audio_app, "PC AUDIO");
    lv_obj_set_style_text_font(s_lbl_audio_app, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_lbl_audio_app, COL_CYAN, 0);
    lv_obj_center(s_lbl_audio_app);

    /* Quick PC Screen Off glass pill in top-right of Now Playing card */
    lv_obj_t *b_scr = lv_button_create(card);
    lv_obj_add_style(b_scr, &s_st_pill, 0);
    lv_obj_add_style(b_scr, &s_st_btn_press, LV_STATE_PRESSED);
    lv_obj_set_size(b_scr, 116, 30);
    lv_obj_align(b_scr, LV_ALIGN_TOP_RIGHT, 2, -4);
    lv_obj_add_event_cb(b_scr, on_pc_cmd_btn, LV_EVENT_CLICKED, (void *)"screen_off");
    lv_obj_t *ls = lv_label_create(b_scr);
    lv_label_set_text(ls, LV_SYMBOL_POWER " Display Off");
    lv_obj_set_style_text_font(ls, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(ls, COL_TEXT_HI, 0);
    lv_obj_center(ls);

    s_lbl_audio_title = lv_label_create(card);
    lv_label_set_text(s_lbl_audio_title, "Waiting for media...");
    lv_label_set_long_mode(s_lbl_audio_title, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_width(s_lbl_audio_title, 412);
    lv_obj_set_style_text_font(s_lbl_audio_title, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(s_lbl_audio_title, COL_TEXT_HI, 0);
    lv_obj_align(s_lbl_audio_title, LV_ALIGN_TOP_LEFT, 0, 30);

    s_lbl_audio_artist = lv_label_create(card);
    lv_label_set_text(s_lbl_audio_artist, "Start nezu-daemon on your PC");
    lv_label_set_long_mode(s_lbl_audio_artist, LV_LABEL_LONG_DOT);
    lv_obj_set_width(s_lbl_audio_artist, 412);
    lv_obj_set_style_text_font(s_lbl_audio_artist, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_audio_artist, COL_TEXT_MID, 0);
    lv_obj_align(s_lbl_audio_artist, LV_ALIGN_BOTTOM_LEFT, 0, 2);

    /* Custom 16-band Liquid Glass Spectrum Card (single widget, <0.4ms draw!) */
    s_spec_view = lv_obj_create(parent);
    lv_obj_add_style(s_spec_view, &s_st_card, 0);
    lv_obj_set_size(s_spec_view, 444, 134);
    lv_obj_align(s_spec_view, LV_ALIGN_TOP_MID, 0, 128);
    lv_obj_remove_flag(s_spec_view, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_spec_view, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_spec_view, spectrum_draw_cb, LV_EVENT_DRAW_POST, NULL);

    /* Transport + Linked PC Volume Card */
    lv_obj_t *ctrl = lv_obj_create(parent);
    lv_obj_add_style(ctrl, &s_st_card, 0);
    lv_obj_set_size(ctrl, 444, 144);
    lv_obj_align(ctrl, LV_ALIGN_TOP_MID, 0, 270);
    lv_obj_remove_flag(ctrl, LV_OBJ_FLAG_SCROLLABLE);
    add_glass_specular_glint(ctrl, 340);

    /* Prev / Play-Pause / Next / Mute */
    const char *cmds[3] = { "prev", "play_pause", "next" };
    const char *icons[3] = { LV_SYMBOL_PREV, LV_SYMBOL_PLAY, LV_SYMBOL_NEXT };
    int xs[3] = { -146, -54, 38 };

    for (int i = 0; i < 3; i++) {
        lv_obj_t *b = lv_button_create(ctrl);
        lv_obj_add_style(b, (i == 1) ? &s_st_btn_accent : &s_st_btn, 0);
        lv_obj_add_style(b, &s_st_btn_press, LV_STATE_PRESSED);
        lv_obj_set_size(b, (i == 1) ? 88 : 72, 54);
        lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
        lv_obj_align(b, LV_ALIGN_TOP_MID, xs[i], 0);
        lv_obj_add_event_cb(b, on_media_btn, LV_EVENT_CLICKED, (void *)cmds[i]);

        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, icons[i]);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(l, COL_TEXT_HI, 0);
        lv_obj_center(l);
        if (i == 1) s_lbl_play_icon = l;
    }

    s_btn_mute = lv_button_create(ctrl);
    lv_obj_add_style(s_btn_mute, &s_st_btn, 0);
    lv_obj_add_style(s_btn_mute, &s_st_btn_press, LV_STATE_PRESSED);
    lv_obj_set_size(s_btn_mute, 84, 54);
    lv_obj_set_style_radius(s_btn_mute, LV_RADIUS_CIRCLE, 0);
    lv_obj_align(s_btn_mute, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_add_event_cb(s_btn_mute, on_media_btn, LV_EVENT_CLICKED, (void *)"mute");
    s_lbl_mute = lv_label_create(s_btn_mute);
    lv_label_set_text(s_lbl_mute, "MUTE");
    lv_obj_set_style_text_font(s_lbl_mute, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_mute, COL_TEXT_HI, 0);
    lv_obj_center(s_lbl_mute);

    /* Linked PC Volume: [-] [====== slider ======] [+] 60% */
    lv_obj_t *b_vm = lv_button_create(ctrl);
    lv_obj_add_style(b_vm, &s_st_pill, 0);
    lv_obj_add_style(b_vm, &s_st_btn_press, LV_STATE_PRESSED);
    lv_obj_set_size(b_vm, 48, 42);
    lv_obj_align(b_vm, LV_ALIGN_BOTTOM_LEFT, 0, 2);
    lv_obj_add_event_cb(b_vm, on_pc_vol_step, LV_EVENT_CLICKED, (void *)(intptr_t)(-5));
    lv_obj_t *lvm = lv_label_create(b_vm);
    lv_label_set_text(lvm, "-");
    lv_obj_set_style_text_font(lvm, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(lvm, COL_TEXT_HI, 0);
    lv_obj_center(lvm);

    s_slider_pc_vol = lv_slider_create(ctrl);
    lv_slider_set_range(s_slider_pc_vol, 0, 100);
    lv_slider_set_value(s_slider_pc_vol, 60, LV_ANIM_OFF);
    lv_obj_set_size(s_slider_pc_vol, 232, 16);
    lv_obj_align(s_slider_pc_vol, LV_ALIGN_BOTTOM_LEFT, 60, -10);
    style_glass_slider(s_slider_pc_vol, COL_CYAN);
    lv_obj_add_event_cb(s_slider_pc_vol, on_pc_vol_slider, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t *b_vp = lv_button_create(ctrl);
    lv_obj_add_style(b_vp, &s_st_pill, 0);
    lv_obj_add_style(b_vp, &s_st_btn_press, LV_STATE_PRESSED);
    lv_obj_set_size(b_vp, 48, 42);
    lv_obj_align(b_vp, LV_ALIGN_BOTTOM_RIGHT, -54, 2);
    lv_obj_add_event_cb(b_vp, on_pc_vol_step, LV_EVENT_CLICKED, (void *)(intptr_t)(5));
    lv_obj_t *lvp = lv_label_create(b_vp);
    lv_label_set_text(lvp, "+");
    lv_obj_set_style_text_font(lvp, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(lvp, COL_TEXT_HI, 0);
    lv_obj_center(lvp);

    s_lbl_pc_vol = lv_label_create(ctrl);
    lv_label_set_text(s_lbl_pc_vol, "60%");
    lv_obj_set_style_text_font(s_lbl_pc_vol, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_pc_vol, COL_CYAN, 0);
    lv_obj_align(s_lbl_pc_vol, LV_ALIGN_BOTTOM_RIGHT, 0, -8);
}

/* ============================================================================
 * Screen 1: Notifications Overlay
 * ============================================================================ */
static void rebuild_notif_list(void);

static void on_notif_card_click(lv_event_t *e)
{
    uint32_t id = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
    if (s_cbs.on_notif_ack) s_cbs.on_notif_ack(id, "dismiss");
    portENTER_CRITICAL(&s_mux);
    for (int i = 0; i < s_notif_count; i++) {
        if (s_notifs[i].id == id) {
            memmove(&s_notifs[i], &s_notifs[i + 1], sizeof(notif_item_t) * (s_notif_count - i - 1));
            s_notif_count--;
            break;
        }
    }
    portEXIT_CRITICAL(&s_mux);
    rebuild_notif_list();
}

static void on_notif_clear_all(lv_event_t *e)
{
    (void)e;
    portENTER_CRITICAL(&s_mux);
    s_notif_count = 0;
    portEXIT_CRITICAL(&s_mux);
    if (s_cbs.on_notif_ack) s_cbs.on_notif_ack(0, "clear_all");
    rebuild_notif_list();
}

static void rebuild_notif_list(void)
{
    notif_item_t copy[NEZU_MAX_NOTIFS];
    int cnt = 0;
    portENTER_CRITICAL(&s_mux);
    cnt = s_notif_count;
    if (cnt > 0) memcpy(copy, s_notifs, sizeof(notif_item_t) * cnt);
    portEXIT_CRITICAL(&s_mux);

    lv_obj_clean(s_notif_list);
    lv_label_set_text_fmt(s_lbl_notif_count, "%d unread", cnt);

    if (cnt == 0) {
        lv_obj_remove_flag(s_lbl_notif_empty, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_add_flag(s_lbl_notif_empty, LV_OBJ_FLAG_HIDDEN);

    for (int i = 0; i < cnt; i++) {
        notif_item_t *n = &copy[i];
        lv_obj_t *card = lv_obj_create(s_notif_list);
        lv_obj_add_style(card, &s_st_card, 0);
        lv_obj_add_style(card, &s_st_btn_press, LV_STATE_PRESSED);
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
        lv_obj_align(dot, LV_ALIGN_TOP_LEFT, 0, 4);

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
    lv_obj_set_size(hdr, 444, 46);
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 6);

    lv_obj_t *title = lv_label_create(hdr);
    lv_label_set_text(title, "Notifications");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(title, COL_TEXT_HI, 0);
    lv_obj_align(title, LV_ALIGN_LEFT_MID, 4, 0);

    s_lbl_notif_count = lv_label_create(hdr);
    lv_label_set_text(s_lbl_notif_count, "0 unread");
    lv_obj_set_style_text_font(s_lbl_notif_count, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_notif_count, COL_CYAN, 0);
    lv_obj_align(s_lbl_notif_count, LV_ALIGN_LEFT_MID, 178, 2);

    lv_obj_t *clr = lv_button_create(hdr);
    lv_obj_add_style(clr, &s_st_pill, 0);
    lv_obj_add_style(clr, &s_st_btn_press, LV_STATE_PRESSED);
    lv_obj_set_size(clr, 98, 40);
    lv_obj_align(clr, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_add_event_cb(clr, on_notif_clear_all, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cl = lv_label_create(clr);
    lv_label_set_text(cl, "Clear All");
    lv_obj_set_style_text_font(cl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(cl, COL_TEXT_HI, 0);
    lv_obj_center(cl);

    s_notif_list = lv_obj_create(parent);
    lv_obj_remove_style_all(s_notif_list);
    lv_obj_set_size(s_notif_list, 448, 356);
    lv_obj_align(s_notif_list, LV_ALIGN_TOP_MID, 0, 58);
    lv_obj_set_flex_flow(s_notif_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_notif_list, 10, 0);
    lv_obj_set_style_pad_all(s_notif_list, 4, 0);
    lv_obj_add_flag(s_notif_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s_notif_list, LV_DIR_VER);

    s_lbl_notif_empty = lv_label_create(parent);
    lv_label_set_text(s_lbl_notif_empty, "All caught up\nDesktop alerts stream here live");
    lv_obj_set_style_text_align(s_lbl_notif_empty, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_lbl_notif_empty, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_notif_empty, COL_TEXT_DIM, 0);
    lv_obj_align(s_lbl_notif_empty, LV_ALIGN_CENTER, 0, 12);
}

/* ============================================================================
 * Screen 2: AI Studio (Provider, Conversation Picker, Long Voice Prompts/Replies)
 * ============================================================================ */
static void update_prov_pills(void)
{
    for (int i = 0; i < 3; i++) {
        if (i == s_prov_idx) {
            lv_obj_set_style_bg_color(s_prov_btns[i], lv_color_hex(0x3B2D7A), 0);
            lv_obj_set_style_bg_grad_color(s_prov_btns[i], lv_color_hex(0x1D1645), 0);
            lv_obj_set_style_border_color(s_prov_btns[i], COL_VIOLET, 0);
            lv_obj_set_style_border_opa(s_prov_btns[i], LV_OPA_COVER, 0);
        } else {
            lv_obj_set_style_bg_color(s_prov_btns[i], COL_GLASS_BTN_TOP, 0);
            lv_obj_set_style_bg_grad_color(s_prov_btns[i], COL_GLASS_BTN_BOT, 0);
            lv_obj_set_style_border_color(s_prov_btns[i], COL_GLASS_RIM, 0);
            lv_obj_set_style_border_opa(s_prov_btns[i], 90, 0);
        }
    }
}

static void on_prov_click(lv_event_t *e)
{
    s_prov_idx = (int)(intptr_t)lv_event_get_user_data(e);
    update_prov_pills();
    s_active_conv_id[0] = '\0';
    strncpy(s_active_conv_title, "+ New Conversation", sizeof(s_active_conv_title) - 1);
    lv_label_set_text_fmt(s_lbl_conv_pick, LV_SYMBOL_LIST " %s", s_active_conv_title);
    if (s_cbs.on_conv_list_req) s_cbs.on_conv_list_req(s_prov_ids[s_prov_idx]);
}

static void on_conv_item_select(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    portENTER_CRITICAL(&s_mux);
    if (idx >= 0 && idx < s_conv_count) {
        strncpy(s_active_conv_id, s_convs[idx].id, sizeof(s_active_conv_id) - 1);
        strncpy(s_active_conv_title, s_convs[idx].title, sizeof(s_active_conv_title) - 1);
    }
    portEXIT_CRITICAL(&s_mux);
    lv_label_set_text_fmt(s_lbl_conv_pick, LV_SYMBOL_LIST " %s", s_active_conv_title);
    lv_obj_add_flag(s_conv_modal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_tileview, LV_OBJ_FLAG_SCROLLABLE);
}

static void on_conv_modal_close(lv_event_t *e)
{
    (void)e;
    lv_obj_add_flag(s_conv_modal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_tileview, LV_OBJ_FLAG_SCROLLABLE);
}

static void rebuild_conv_modal(void)
{
    nezu_conv_item_t copy[NEZU_MAX_CONVS];
    int cnt = 0;
    portENTER_CRITICAL(&s_mux);
    cnt = s_conv_count;
    if (cnt > 0) memcpy(copy, s_convs, sizeof(nezu_conv_item_t) * cnt);
    portEXIT_CRITICAL(&s_mux);

    lv_obj_clean(s_conv_modal_list);
    if (cnt == 0) {
        lv_obj_t *lbl = lv_label_create(s_conv_modal_list);
        lv_label_set_text(lbl, "Fetching conversations from PC...\nMake sure nezu-daemon is running.");
        lv_obj_set_style_text_color(lbl, COL_TEXT_MID, 0);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
        return;
    }

    for (int i = 0; i < cnt; i++) {
        lv_obj_t *b = lv_button_create(s_conv_modal_list);
        lv_obj_add_style(b, &s_st_btn, 0);
        lv_obj_add_style(b, &s_st_btn_press, LV_STATE_PRESSED);
        lv_obj_set_size(b, 404, 52);
        lv_obj_add_event_cb(b, on_conv_item_select, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        lv_obj_t *t = lv_label_create(b);
        lv_label_set_text(t, copy[i].title);
        lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
        lv_obj_set_width(t, 316);
        lv_obj_set_style_text_font(t, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(t, (i == 0 && copy[i].id[0] == '\0') ? COL_CYAN : COL_TEXT_HI, 0);
        lv_obj_align(t, LV_ALIGN_LEFT_MID, 4, 0);

        if (copy[i].age[0]) {
            lv_obj_t *a = lv_label_create(b);
            lv_label_set_text(a, copy[i].age);
            lv_obj_set_style_text_font(a, &lv_font_montserrat_12, 0);
            lv_obj_set_style_text_color(a, COL_TEXT_DIM, 0);
            lv_obj_align(a, LV_ALIGN_RIGHT_MID, -4, 0);
        }
    }
}

static void on_conv_pick_click(lv_event_t *e)
{
    (void)e;
    if (s_cbs.on_conv_list_req) s_cbs.on_conv_list_req(s_prov_ids[s_prov_idx]);
    rebuild_conv_modal();
    lv_obj_remove_flag(s_conv_modal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_tileview, LV_OBJ_FLAG_SCROLLABLE);
}

static void apply_ai_badge(nezu_ai_state_t st)
{
    switch (st) {
    case NEZU_AI_LISTENING:
        lv_label_set_text(s_lbl_ai_badge, "LISTENING");
        lv_obj_set_style_text_color(s_lbl_ai_badge, COL_CYAN, 0);
        lv_obj_set_style_border_color(s_btn_voice, COL_ROSE, 0);
        lv_obj_set_style_bg_color(s_btn_voice, lv_color_hex(0x6E1B3A), 0);
        lv_obj_remove_flag(s_btn_cancel, LV_OBJ_FLAG_HIDDEN);
        break;
    case NEZU_AI_THINKING:
        lv_label_set_text(s_lbl_ai_badge, "THINKING");
        lv_obj_set_style_text_color(s_lbl_ai_badge, COL_VIOLET, 0);
        lv_label_set_text(s_lbl_voice_btn, "Working...");
        lv_obj_remove_flag(s_btn_cancel, LV_OBJ_FLAG_HIDDEN);
        break;
    case NEZU_AI_SPEAKING:
        lv_label_set_text(s_lbl_ai_badge, "SPEAKING");
        lv_obj_set_style_text_color(s_lbl_ai_badge, COL_MINT, 0);
        lv_label_set_text(s_lbl_voice_btn, LV_SYMBOL_AUDIO " Speak");
        lv_obj_add_flag(s_btn_cancel, LV_OBJ_FLAG_HIDDEN);
        break;
    case NEZU_AI_ERROR:
        lv_label_set_text(s_lbl_ai_badge, "ERROR");
        lv_obj_set_style_text_color(s_lbl_ai_badge, COL_ROSE, 0);
        lv_label_set_text(s_lbl_voice_btn, LV_SYMBOL_AUDIO " Speak");
        lv_obj_set_style_border_color(s_btn_voice, COL_CYAN, 0);
        lv_obj_set_style_bg_color(s_btn_voice, lv_color_hex(0x1E6A8F), 0);
        lv_obj_add_flag(s_btn_cancel, LV_OBJ_FLAG_HIDDEN);
        break;
    default:
        lv_label_set_text(s_lbl_ai_badge, "READY");
        lv_obj_set_style_text_color(s_lbl_ai_badge, COL_MINT, 0);
        lv_label_set_text(s_lbl_voice_btn, LV_SYMBOL_AUDIO " Speak");
        lv_obj_set_style_border_color(s_btn_voice, COL_CYAN, 0);
        lv_obj_set_style_bg_color(s_btn_voice, lv_color_hex(0x1E6A8F), 0);
        lv_obj_add_flag(s_btn_cancel, LV_OBJ_FLAG_HIDDEN);
        break;
    }
}

static void on_voice_btn_click(lv_event_t *e)
{
    (void)e;
    if (s_ai_state == NEZU_AI_LISTENING) {
        s_ai_state = NEZU_AI_THINKING;
        apply_ai_badge(s_ai_state);
        if (s_cbs.on_voice_ctrl) {
            s_cbs.on_voice_ctrl("stop", s_prov_ids[s_prov_idx], s_active_conv_id, s_voice_mode);
        }
    } else {
        s_ai_state = NEZU_AI_LISTENING;
        s_rec_start_ms = esp_timer_get_time() / 1000;
        apply_ai_badge(s_ai_state);
        lv_label_set_text(s_lbl_voice_btn, LV_SYMBOL_STOP " Send 0:00");
        lv_label_set_text(s_lbl_ai_body, "Listening on dual-mic array...\nSpeak your full prompt, then tap Send.");
        if (s_cbs.on_voice_ctrl) {
            s_cbs.on_voice_ctrl("start", s_prov_ids[s_prov_idx], s_active_conv_id, s_voice_mode);
        }
    }
}

static void on_voice_cancel_click(lv_event_t *e)
{
    (void)e;
    s_ai_state = NEZU_AI_IDLE;
    apply_ai_badge(s_ai_state);
    if (s_cbs.on_voice_ctrl) {
        s_cbs.on_voice_ctrl("cancel", s_prov_ids[s_prov_idx], s_active_conv_id, s_voice_mode);
    }
}

static void on_vmode_toggle(lv_event_t *e)
{
    (void)e;
    s_voice_mode = !s_voice_mode;
    lv_label_set_text(s_lbl_vmode, s_voice_mode ? "Voice: ON" : "Text Only");
    lv_obj_set_style_border_color(s_btn_vmode, s_voice_mode ? COL_MINT : COL_GLASS_RIM, 0);
}

static void build_ai_screen(lv_obj_t *parent)
{
    /* 1. Provider Switcher Row: Claude / Codex / Antigravity */
    lv_obj_t *prow = lv_obj_create(parent);
    lv_obj_remove_style_all(prow);
    lv_obj_set_size(prow, 444, 44);
    lv_obj_align(prow, LV_ALIGN_TOP_MID, 0, 4);
    lv_obj_set_flex_flow(prow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(prow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    for (int i = 0; i < 3; i++) {
        lv_obj_t *b = lv_button_create(prow);
        lv_obj_add_style(b, &s_st_pill, 0);
        lv_obj_add_style(b, &s_st_btn_press, LV_STATE_PRESSED);
        lv_obj_set_size(b, 142, 40);
        lv_obj_add_event_cb(b, on_prov_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, s_prov_labels[i]);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(l, COL_TEXT_HI, 0);
        lv_obj_center(l);
        s_prov_btns[i] = b;
    }
    update_prov_pills();

    /* 2. Conversation Picker Pill + Status Badge */
    s_btn_conv_pick = lv_button_create(parent);
    lv_obj_add_style(s_btn_conv_pick, &s_st_btn, 0);
    lv_obj_add_style(s_btn_conv_pick, &s_st_btn_press, LV_STATE_PRESSED);
    lv_obj_set_size(s_btn_conv_pick, 336, 42);
    lv_obj_align(s_btn_conv_pick, LV_ALIGN_TOP_LEFT, 18, 54);
    lv_obj_add_event_cb(s_btn_conv_pick, on_conv_pick_click, LV_EVENT_CLICKED, NULL);

    s_lbl_conv_pick = lv_label_create(s_btn_conv_pick);
    lv_label_set_text(s_lbl_conv_pick, LV_SYMBOL_LIST " + New Conversation");
    lv_label_set_long_mode(s_lbl_conv_pick, LV_LABEL_LONG_DOT);
    lv_obj_set_width(s_lbl_conv_pick, 308);
    lv_obj_set_style_text_font(s_lbl_conv_pick, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_conv_pick, COL_TEXT_HI, 0);
    lv_obj_align(s_lbl_conv_pick, LV_ALIGN_LEFT_MID, 6, 0);

    lv_obj_t *badge = lv_obj_create(parent);
    lv_obj_add_style(badge, &s_st_pill, 0);
    lv_obj_set_size(badge, 100, 42);
    lv_obj_align(badge, LV_ALIGN_TOP_RIGHT, -18, 54);
    lv_obj_remove_flag(badge, LV_OBJ_FLAG_SCROLLABLE);

    s_lbl_ai_badge = lv_label_create(badge);
    lv_label_set_text(s_lbl_ai_badge, "READY");
    lv_obj_set_style_text_font(s_lbl_ai_badge, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_lbl_ai_badge, COL_MINT, 0);
    lv_obj_center(s_lbl_ai_badge);

    /* 3. Scrollable Long-Prompt / Long-Reply Liquid Glass Reader (16 KB PSRAM buffer) */
    s_ai_scroll = lv_obj_create(parent);
    lv_obj_add_style(s_ai_scroll, &s_st_card, 0);
    lv_obj_set_size(s_ai_scroll, 444, 244);
    lv_obj_align(s_ai_scroll, LV_ALIGN_TOP_MID, 0, 104);
    lv_obj_add_flag(s_ai_scroll, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s_ai_scroll, LV_DIR_VER);

    s_lbl_ai_body = lv_label_create(s_ai_scroll);
    lv_label_set_text(s_lbl_ai_body,
        "Choose Claude, Codex, or Antigravity above.\n\n"
        "Tap the conversation bar to resume an existing thread, "
        "or tap Speak below to dictate a long voice prompt.");
    lv_obj_set_width(s_lbl_ai_body, 408);
    lv_label_set_long_mode(s_lbl_ai_body, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_lbl_ai_body, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_ai_body, COL_TEXT_HI, 0);
    lv_obj_align(s_lbl_ai_body, LV_ALIGN_TOP_LEFT, 0, 0);

    /* 4. Bottom Voice Control Bar */
    lv_obj_t *brow = lv_obj_create(parent);
    lv_obj_remove_style_all(brow);
    lv_obj_set_size(brow, 444, 58);
    lv_obj_align(brow, LV_ALIGN_BOTTOM_MID, 0, -4);
    lv_obj_set_flex_flow(brow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(brow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    s_btn_voice = lv_button_create(brow);
    lv_obj_add_style(s_btn_voice, &s_st_btn_accent, 0);
    lv_obj_add_style(s_btn_voice, &s_st_btn_press, LV_STATE_PRESSED);
    lv_obj_set_size(s_btn_voice, 212, 54);
    lv_obj_set_style_radius(s_btn_voice, LV_RADIUS_CIRCLE, 0);
    lv_obj_add_event_cb(s_btn_voice, on_voice_btn_click, LV_EVENT_CLICKED, NULL);
    s_lbl_voice_btn = lv_label_create(s_btn_voice);
    lv_label_set_text(s_lbl_voice_btn, LV_SYMBOL_AUDIO " Speak");
    lv_obj_set_style_text_font(s_lbl_voice_btn, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_voice_btn, COL_TEXT_HI, 0);
    lv_obj_center(s_lbl_voice_btn);

    s_btn_vmode = lv_button_create(brow);
    lv_obj_add_style(s_btn_vmode, &s_st_pill, 0);
    lv_obj_add_style(s_btn_vmode, &s_st_btn_press, LV_STATE_PRESSED);
    lv_obj_set_size(s_btn_vmode, 124, 54);
    lv_obj_set_style_border_color(s_btn_vmode, COL_MINT, 0);
    lv_obj_add_event_cb(s_btn_vmode, on_vmode_toggle, LV_EVENT_CLICKED, NULL);
    s_lbl_vmode = lv_label_create(s_btn_vmode);
    lv_label_set_text(s_lbl_vmode, "Voice: ON");
    lv_obj_set_style_text_font(s_lbl_vmode, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_vmode, COL_TEXT_HI, 0);
    lv_obj_center(s_lbl_vmode);

    s_btn_cancel = lv_button_create(brow);
    lv_obj_add_style(s_btn_cancel, &s_st_pill, 0);
    lv_obj_add_style(s_btn_cancel, &s_st_btn_press, LV_STATE_PRESSED);
    lv_obj_set_size(s_btn_cancel, 92, 54);
    lv_obj_set_style_border_color(s_btn_cancel, COL_ROSE, 0);
    lv_obj_add_event_cb(s_btn_cancel, on_voice_cancel_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lc = lv_label_create(s_btn_cancel);
    lv_label_set_text(lc, "Cancel");
    lv_obj_set_style_text_font(lc, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lc, COL_ROSE, 0);
    lv_obj_center(lc);
    lv_obj_add_flag(s_btn_cancel, LV_OBJ_FLAG_HIDDEN);
}

/* ============================================================================
 * Screen 3: Linked PC Controls, Display/Audio Settings & AXP2101 Power
 * ============================================================================ */
static void on_bright_changed(lv_event_t *e)
{
    (void)e;
    s_brightness = (int)lv_slider_get_value(s_slider_bright);
    s_dimmed = false;
    lv_label_set_text_fmt(s_lbl_bright_val, "%d%%", s_brightness);
    if (s_cbs.on_brightness_changed) s_cbs.on_brightness_changed(s_brightness);
}

static void on_dev_vol_changed(lv_event_t *e)
{
    (void)e;
    int v = (int)lv_slider_get_value(s_slider_dev_vol);
    lv_label_set_text_fmt(s_lbl_dev_vol_val, "%d%%", v);
    if (s_cbs.on_device_vol_changed) s_cbs.on_device_vol_changed(v);
}

static void on_wifi_toggle(lv_event_t *e)
{
    (void)e;
    bool next = !nezu_transport_is_wifi_enabled();
    if (s_cbs.on_wifi_toggled) s_cbs.on_wifi_toggled(next);
    lv_label_set_text(s_lbl_wifi, next ? "Wi-Fi: ON" : "Wi-Fi: OFF");
    lv_obj_set_style_border_color(s_btn_wifi, next ? COL_CYAN : COL_GLASS_RIM, 0);
}

static void on_dim_click(lv_event_t *e)
{
    (void)e;
    s_dimmed = !s_dimmed;
    if (s_cbs.on_brightness_changed) s_cbs.on_brightness_changed(s_dimmed ? 8 : s_brightness);
}

static void on_reboot_click(lv_event_t *e)
{
    (void)e;
    if (s_cbs.on_reboot) s_cbs.on_reboot();
}

static void build_settings_screen(lv_obj_t *parent)
{
    /* 1. Linked Computer Quick Controls Card */
    lv_obj_t *pcc = lv_obj_create(parent);
    lv_obj_add_style(pcc, &s_st_card, 0);
    lv_obj_set_size(pcc, 444, 102);
    lv_obj_align(pcc, LV_ALIGN_TOP_MID, 0, 4);
    lv_obj_remove_flag(pcc, LV_OBJ_FLAG_SCROLLABLE);
    add_glass_specular_glint(pcc, 340);

    lv_obj_t *pl = lv_label_create(pcc);
    lv_label_set_text(pl, "Linked Computer");
    lv_obj_set_style_text_font(pl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(pl, COL_CYAN, 0);
    lv_obj_align(pl, LV_ALIGN_TOP_LEFT, 0, -4);

    lv_obj_t *prow = lv_obj_create(pcc);
    lv_obj_remove_style_all(prow);
    lv_obj_set_size(prow, 416, 54);
    lv_obj_align(prow, LV_ALIGN_BOTTOM_MID, 0, 2);
    lv_obj_set_flex_flow(prow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(prow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    const char *pc_labels[3] = { "Screens Off", "Wake PC", "Lock PC" };
    const char *pc_cmds[3]   = { "screen_off",  "screen_wake", "lock" };
    for (int i = 0; i < 3; i++) {
        lv_obj_t *b = lv_button_create(prow);
        lv_obj_add_style(b, (i == 0) ? &s_st_btn_accent : &s_st_btn, 0);
        lv_obj_add_style(b, &s_st_btn_press, LV_STATE_PRESSED);
        lv_obj_set_size(b, 132, 48);
        lv_obj_add_event_cb(b, on_pc_cmd_btn, LV_EVENT_CLICKED, (void *)pc_cmds[i]);
        lv_obj_t *t = lv_label_create(b);
        lv_label_set_text(t, pc_labels[i]);
        lv_obj_set_style_text_font(t, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(t, COL_TEXT_HI, 0);
        lv_obj_center(t);
    }

    /* 2. Device Brightness & Speaker Volume Sliders */
    lv_obj_t *sliders = lv_obj_create(parent);
    lv_obj_add_style(sliders, &s_st_card, 0);
    lv_obj_set_size(sliders, 444, 134);
    lv_obj_align(sliders, LV_ALIGN_TOP_MID, 0, 114);
    lv_obj_remove_flag(sliders, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *lb1 = lv_label_create(sliders);
    lv_label_set_text(lb1, "AMOLED Brightness");
    lv_obj_set_style_text_font(lb1, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lb1, COL_TEXT_HI, 0);
    lv_obj_align(lb1, LV_ALIGN_TOP_LEFT, 0, -2);

    s_lbl_bright_val = lv_label_create(sliders);
    lv_label_set_text_fmt(s_lbl_bright_val, "%d%%", s_brightness);
    lv_obj_set_style_text_font(s_lbl_bright_val, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_bright_val, COL_CYAN, 0);
    lv_obj_align(s_lbl_bright_val, LV_ALIGN_TOP_RIGHT, 0, -2);

    s_slider_bright = lv_slider_create(sliders);
    lv_slider_set_range(s_slider_bright, 10, 100);
    lv_slider_set_value(s_slider_bright, s_brightness, LV_ANIM_OFF);
    lv_obj_set_size(s_slider_bright, 408, 14);
    lv_obj_align(s_slider_bright, LV_ALIGN_TOP_MID, 0, 24);
    style_glass_slider(s_slider_bright, COL_CYAN);
    lv_obj_add_event_cb(s_slider_bright, on_bright_changed, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t *lb2 = lv_label_create(sliders);
    lv_label_set_text(lb2, "Device Speaker (ES8311)");
    lv_obj_set_style_text_font(lb2, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lb2, COL_TEXT_HI, 0);
    lv_obj_align(lb2, LV_ALIGN_TOP_LEFT, 0, 58);

    s_lbl_dev_vol_val = lv_label_create(sliders);
    lv_label_set_text(s_lbl_dev_vol_val, "70%");
    lv_obj_set_style_text_font(s_lbl_dev_vol_val, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_dev_vol_val, COL_VIOLET, 0);
    lv_obj_align(s_lbl_dev_vol_val, LV_ALIGN_TOP_RIGHT, 0, 58);

    s_slider_dev_vol = lv_slider_create(sliders);
    lv_slider_set_range(s_slider_dev_vol, 0, 100);
    lv_slider_set_value(s_slider_dev_vol, 70, LV_ANIM_OFF);
    lv_obj_set_size(s_slider_dev_vol, 408, 14);
    lv_obj_align(s_slider_dev_vol, LV_ALIGN_TOP_MID, 0, 84);
    style_glass_slider(s_slider_dev_vol, COL_VIOLET);
    lv_obj_add_event_cb(s_slider_dev_vol, on_dev_vol_changed, LV_EVENT_VALUE_CHANGED, NULL);

    /* 3. Battery & Power Card (AXP2101) */
    lv_obj_t *pwr = lv_obj_create(parent);
    lv_obj_add_style(pwr, &s_st_card, 0);
    lv_obj_set_size(pwr, 444, 104);
    lv_obj_align(pwr, LV_ALIGN_TOP_MID, 0, 256);
    lv_obj_remove_flag(pwr, LV_OBJ_FLAG_SCROLLABLE);

    s_lbl_bat_pct = lv_label_create(pwr);
    lv_label_set_text(s_lbl_bat_pct, "--%");
    lv_obj_set_style_text_font(s_lbl_bat_pct, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(s_lbl_bat_pct, COL_TEXT_HI, 0);
    lv_obj_align(s_lbl_bat_pct, LV_ALIGN_TOP_LEFT, 0, -4);

    s_lbl_pwr_status = lv_label_create(pwr);
    lv_label_set_text(s_lbl_pwr_status, "USB Power");
    lv_obj_set_style_text_font(s_lbl_pwr_status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_pwr_status, COL_MINT, 0);
    lv_obj_align(s_lbl_pwr_status, LV_ALIGN_TOP_RIGHT, 0, 2);

    s_lbl_bat_mv = lv_label_create(pwr);
    lv_label_set_text(s_lbl_bat_mv, "VBAT -- mV  |  VBUS -- mV");
    lv_obj_set_style_text_font(s_lbl_bat_mv, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_lbl_bat_mv, COL_TEXT_MID, 0);
    lv_obj_align(s_lbl_bat_mv, LV_ALIGN_TOP_RIGHT, 0, 24);

    s_bar_bat = lv_bar_create(pwr);
    lv_bar_set_range(s_bar_bat, 0, 100);
    lv_bar_set_value(s_bar_bat, 100, LV_ANIM_OFF);
    lv_obj_set_size(s_bar_bat, 412, 10);
    lv_obj_align(s_bar_bat, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(s_bar_bat, lv_color_hex(0x1B2B47), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bar_bat, COL_MINT, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_bar_bat, 5, LV_PART_MAIN);
    lv_obj_set_style_radius(s_bar_bat, 5, LV_PART_INDICATOR);

    /* 4. System Action Row */
    lv_obj_t *srow = lv_obj_create(parent);
    lv_obj_remove_style_all(srow);
    lv_obj_set_size(srow, 444, 52);
    lv_obj_align(srow, LV_ALIGN_BOTTOM_MID, 0, -2);
    lv_obj_set_flex_flow(srow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(srow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    s_btn_wifi = lv_button_create(srow);
    lv_obj_add_style(s_btn_wifi, &s_st_btn, 0);
    lv_obj_add_style(s_btn_wifi, &s_st_btn_press, LV_STATE_PRESSED);
    lv_obj_set_size(s_btn_wifi, 140, 46);
    lv_obj_add_event_cb(s_btn_wifi, on_wifi_toggle, LV_EVENT_CLICKED, NULL);
    s_lbl_wifi = lv_label_create(s_btn_wifi);
    lv_label_set_text(s_lbl_wifi, nezu_transport_is_wifi_enabled() ? "Wi-Fi: ON" : "Wi-Fi: OFF");
    lv_obj_set_style_text_font(s_lbl_wifi, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_wifi, COL_TEXT_HI, 0);
    lv_obj_center(s_lbl_wifi);

    lv_obj_t *b_dim = lv_button_create(srow);
    lv_obj_add_style(b_dim, &s_st_btn, 0);
    lv_obj_add_style(b_dim, &s_st_btn_press, LV_STATE_PRESSED);
    lv_obj_set_size(b_dim, 140, 46);
    lv_obj_add_event_cb(b_dim, on_dim_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ld = lv_label_create(b_dim);
    lv_label_set_text(ld, "Dim OLED");
    lv_obj_set_style_text_font(ld, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(ld, COL_TEXT_HI, 0);
    lv_obj_center(ld);

    lv_obj_t *b_reb = lv_button_create(srow);
    lv_obj_add_style(b_reb, &s_st_btn, 0);
    lv_obj_add_style(b_reb, &s_st_btn_press, LV_STATE_PRESSED);
    lv_obj_set_size(b_reb, 140, 46);
    lv_obj_set_style_border_color(b_reb, COL_ROSE, 0);
    lv_obj_add_event_cb(b_reb, on_reboot_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lr = lv_label_create(b_reb);
    lv_label_set_text(lr, "Reboot");
    lv_obj_set_style_text_font(lr, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lr, COL_ROSE, 0);
    lv_obj_center(lr);
}

/* ============================================================================
 * 30 Hz LVGL-Thread Tick: Consumes Lock-Free Mailbox + Animates Spectrum/Timer
 * ============================================================================ */
static void ui_tick_cb(lv_timer_t *t)
{
    (void)t;

    /* 1. Animate 16-band spectrum ONLY when Audio tile is visible */
    if (s_active_tile == 0) {
        static uint8_t idle_phase = 0;
        idle_phase++;
        bool moved = false;
        for (int i = 0; i < NEZU_SPECTRUM_BARS; i++) {
            /* Gentle living glass baseline when PC is silent */
            uint8_t floor_v = (uint8_t)(10 + (((idle_phase >> 2) + i * 3) & 7));
            uint8_t tgt = s_spec_target[i] > floor_v ? s_spec_target[i] : floor_v;
            uint8_t old = s_spec_cur[i];
            if (tgt > old) {
                s_spec_cur[i] = (uint8_t)((old + (uint16_t)tgt * 3) / 4);
            } else if (old > floor_v + 4) {
                s_spec_cur[i] = (uint8_t)(old - 5);
            } else {
                s_spec_cur[i] = floor_v;
            }
            if (s_spec_cur[i] >= s_spec_peak[i]) {
                s_spec_peak[i] = s_spec_cur[i];
            } else if (s_spec_peak[i] > floor_v + 2) {
                s_spec_peak[i] = (uint8_t)(s_spec_peak[i] - 2);
            }
            if (s_spec_cur[i] != old || s_spec_peak[i] > floor_v + 2) moved = true;
        }
        if (moved) lv_obj_invalidate(s_spec_view);
    }

    /* 2. Live recording elapsed counter while AI voice mode is listening */
    if (s_ai_state == NEZU_AI_LISTENING && s_active_tile == 2) {
        int sec = (int)((esp_timer_get_time() / 1000 - s_rec_start_ms) / 1000);
        if (sec < 0) sec = 0;
        lv_label_set_text_fmt(s_lbl_voice_btn, LV_SYMBOL_STOP " Send %d:%02d", sec / 60, sec % 60);
    }

    /* 3. Consume dirty mailbox flags in one atomic swap */
    uint32_t d = 0;
    portENTER_CRITICAL(&s_mux);
    d = s_dirty;
    s_dirty = 0;
    portEXIT_CRITICAL(&s_mux);
    if (!d) return;

    if (d & DIRTY_CLOCK) {
        char clk[16];
        nezu_link_mode_t lm;
        portENTER_CRITICAL(&s_mux);
        strncpy(clk, s_mb_clock, sizeof(clk));
        lm = s_mb_link;
        portEXIT_CRITICAL(&s_mux);

        lv_label_set_text(s_lbl_clock, clk);
        switch (lm) {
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
    }

    if (d & DIRTY_POWER) {
        nezu_power_info_t pwr;
        portENTER_CRITICAL(&s_mux);
        pwr = s_mb_pwr;
        portEXIT_CRITICAL(&s_mux);

        if (!pwr.present) {
            lv_label_set_text(s_lbl_bat_top, "USB");
            lv_label_set_text(s_lbl_bat_pct, "USB");
            lv_label_set_text(s_lbl_pwr_status, "PMU N/A");
        } else if (!pwr.bat_connected) {
            lv_label_set_text(s_lbl_bat_top, "USB");
            lv_label_set_text(s_lbl_bat_pct, "AC");
            lv_label_set_text(s_lbl_pwr_status, "USB Only");
            lv_obj_set_style_text_color(s_lbl_pwr_status, COL_CYAN, 0);
            lv_bar_set_value(s_bar_bat, 100, LV_ANIM_OFF);
        } else {
            lv_label_set_text_fmt(s_lbl_bat_top, "%s%u%%", pwr.charging ? "+" : "", pwr.bat_percent);
            lv_label_set_text_fmt(s_lbl_bat_pct, "%u%%", pwr.bat_percent);
            lv_bar_set_value(s_bar_bat, pwr.bat_percent, LV_ANIM_OFF);
            if (pwr.charging) {
                lv_label_set_text(s_lbl_pwr_status, "Charging");
                lv_obj_set_style_text_color(s_lbl_pwr_status, COL_MINT, 0);
            } else if (pwr.vbus_connected) {
                lv_label_set_text(s_lbl_pwr_status, "Full / USB");
                lv_obj_set_style_text_color(s_lbl_pwr_status, COL_CYAN, 0);
            } else {
                lv_label_set_text(s_lbl_pwr_status, "On Battery");
                lv_obj_set_style_text_color(s_lbl_pwr_status, pwr.bat_percent < 20 ? COL_ROSE : COL_AMBER, 0);
            }
        }
        lv_label_set_text_fmt(s_lbl_bat_mv, "VBAT %umV | VBUS %umV", pwr.bat_mv, pwr.vbus_mv);
    }

    if (d & DIRTY_AUDIO) {
        char title[96], artist[96], app[24];
        bool playing, muted;
        int vol;
        portENTER_CRITICAL(&s_mux);
        strncpy(title, s_mb_audio_title, sizeof(title));
        strncpy(artist, s_mb_audio_artist, sizeof(artist));
        strncpy(app, s_mb_audio_app, sizeof(app));
        playing = s_mb_audio_playing;
        muted = s_mb_audio_muted;
        vol = s_mb_audio_vol;
        portEXIT_CRITICAL(&s_mux);

        lv_label_set_text(s_lbl_audio_app, app);
        lv_label_set_text(s_lbl_audio_title, title[0] ? title : "Nothing Playing");
        lv_label_set_text(s_lbl_audio_artist, artist);
        lv_label_set_text(s_lbl_play_icon, playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
        lv_label_set_text(s_lbl_mute, muted ? "MUTED" : "MUTE");
        lv_obj_set_style_border_color(s_btn_mute, muted ? COL_ROSE : COL_GLASS_RIM, 0);
        if (vol >= 0 && vol <= 100) {
            s_updating_pc_vol = true;
            lv_slider_set_value(s_slider_pc_vol, vol, LV_ANIM_OFF);
            lv_label_set_text_fmt(s_lbl_pc_vol, muted ? "MUTE" : "%d%%", vol);
            s_updating_pc_vol = false;
        }
    }

    if (d & DIRTY_NOTIFS) {
        rebuild_notif_list();
    }

    if (d & DIRTY_AI) {
        apply_ai_badge(s_ai_state);
        if (s_ai_text_buf) {
            lv_label_set_text(s_lbl_ai_body, s_ai_text_buf);
            /* Auto-scroll smoothly to bottom so streaming text stays in view */
            lv_obj_scroll_to_y(s_ai_scroll, LV_COORD_MAX, LV_ANIM_OFF);
        }
    }

    if (d & DIRTY_CONVS) {
        if (!lv_obj_has_flag(s_conv_modal, LV_OBJ_FLAG_HIDDEN)) {
            rebuild_conv_modal();
        }
    }
}

void nezu_ui_init(const nezu_ui_callbacks_t *cbs)
{
    if (cbs) s_cbs = *cbs;

    s_ai_text_buf = (char *)heap_caps_calloc(1, AI_TEXT_BUF_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    generate_liquid_glass_wallpaper();
    init_styles();

    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x050812), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    /* Zero-cost pre-rendered Liquid Glass refractive backdrop image */
    if (s_bg_pixels) {
        lv_obj_t *bg = lv_image_create(scr);
        lv_image_set_src(bg, &s_bg_dsc);
        lv_obj_set_pos(bg, 0, 0);
        lv_obj_remove_flag(bg, LV_OBJ_FLAG_CLICKABLE);
    }

    /* Slim Top Status Bar */
    s_lbl_clock = lv_label_create(scr);
    lv_label_set_text(s_lbl_clock, "--:--");
    lv_obj_set_style_text_font(s_lbl_clock, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_clock, COL_TEXT_HI, 0);
    lv_obj_align(s_lbl_clock, LV_ALIGN_TOP_LEFT, 20, 10);

    s_pill_link = lv_obj_create(scr);
    lv_obj_add_style(s_pill_link, &s_st_pill, 0);
    lv_obj_set_size(s_pill_link, 96, 24);
    lv_obj_align(s_pill_link, LV_ALIGN_TOP_MID, 0, 8);
    lv_obj_remove_flag(s_pill_link, LV_OBJ_FLAG_SCROLLABLE);
    s_lbl_link = lv_label_create(s_pill_link);
    lv_label_set_text(s_lbl_link, "OFFLINE");
    lv_obj_set_style_text_font(s_lbl_link, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_lbl_link, COL_TEXT_MID, 0);
    lv_obj_center(s_lbl_link);

    s_lbl_bat_top = lv_label_create(scr);
    lv_label_set_text(s_lbl_bat_top, "--%");
    lv_obj_set_style_text_font(s_lbl_bat_top, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_bat_top, COL_MINT, 0);
    lv_obj_align(s_lbl_bat_top, LV_ALIGN_TOP_RIGHT, -20, 10);

    /* Full-Screen Left/Right Swipe Carousel (NO bottom dock!) */
    s_tileview = lv_tileview_create(scr);
    lv_obj_set_size(s_tileview, 480, 422);
    lv_obj_set_pos(s_tileview, 0, 36);
    lv_obj_set_style_bg_opa(s_tileview, LV_OPA_TRANSP, 0);
    lv_obj_set_scrollbar_mode(s_tileview, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_event_cb(s_tileview, on_tile_changed, LV_EVENT_VALUE_CHANGED, NULL);

    for (int i = 0; i < 4; i++) {
        s_tiles[i] = lv_tileview_add_tile(s_tileview, i, 0, LV_DIR_HOR);
        lv_obj_set_style_bg_opa(s_tiles[i], LV_OPA_TRANSP, 0);
        lv_obj_remove_flag(s_tiles[i], LV_OBJ_FLAG_SCROLLABLE);
    }

    build_audio_screen(s_tiles[0]);
    build_notif_screen(s_tiles[1]);
    build_ai_screen(s_tiles[2]);
    build_settings_screen(s_tiles[3]);

    /* Minimal Floating Carousel Pagination Dots */
    lv_obj_t *dot_row = lv_obj_create(scr);
    lv_obj_remove_style_all(dot_row);
    lv_obj_set_size(dot_row, 110, 14);
    lv_obj_align(dot_row, LV_ALIGN_BOTTOM_MID, 0, -6);
    lv_obj_set_flex_flow(dot_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(dot_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(dot_row, 8, 0);
    lv_obj_remove_flag(dot_row, LV_OBJ_FLAG_CLICKABLE);

    for (int i = 0; i < 4; i++) {
        s_dots[i] = lv_obj_create(dot_row);
        lv_obj_remove_style_all(s_dots[i]);
        lv_obj_set_style_radius(s_dots[i], LV_RADIUS_CIRCLE, 0);
    }
    update_carousel_dots(0);

    /* Liquid Glass Conversation Picker Modal Overlay (for AI Studio) */
    s_conv_modal = lv_obj_create(scr);
    lv_obj_add_style(s_conv_modal, &s_st_card, 0);
    lv_obj_set_style_bg_opa(s_conv_modal, 238, 0);
    lv_obj_set_size(s_conv_modal, 448, 424);
    lv_obj_center(s_conv_modal);
    lv_obj_remove_flag(s_conv_modal, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *m_ttl = lv_label_create(s_conv_modal);
    lv_label_set_text(m_ttl, "Select Conversation");
    lv_obj_set_style_text_font(m_ttl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(m_ttl, COL_TEXT_HI, 0);
    lv_obj_align(m_ttl, LV_ALIGN_TOP_LEFT, 4, 2);

    lv_obj_t *m_cls = lv_button_create(s_conv_modal);
    lv_obj_add_style(m_cls, &s_st_pill, 0);
    lv_obj_add_style(m_cls, &s_st_btn_press, LV_STATE_PRESSED);
    lv_obj_set_size(m_cls, 76, 36);
    lv_obj_align(m_cls, LV_ALIGN_TOP_RIGHT, 0, -2);
    lv_obj_add_event_cb(m_cls, on_conv_modal_close, LV_EVENT_CLICKED, NULL);
    lv_obj_t *mcl = lv_label_create(m_cls);
    lv_label_set_text(mcl, "Close");
    lv_obj_set_style_text_font(mcl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(mcl, COL_TEXT_HI, 0);
    lv_obj_center(mcl);

    s_conv_modal_list = lv_obj_create(s_conv_modal);
    lv_obj_remove_style_all(s_conv_modal_list);
    lv_obj_set_size(s_conv_modal_list, 416, 348);
    lv_obj_align(s_conv_modal_list, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_flex_flow(s_conv_modal_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_conv_modal_list, 8, 0);
    lv_obj_add_flag(s_conv_modal_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s_conv_modal_list, LV_DIR_VER);
    lv_obj_add_flag(s_conv_modal, LV_OBJ_FLAG_HIDDEN);

    /* 30 Hz lock-free UI consumer + smooth spectrum tick */
    lv_timer_create(ui_tick_cb, 33, NULL);
    lv_obj_invalidate(scr);
}

/* ============================================================================
 * Lock-Free Spinlock Post Functions (NEVER block USB/Wi-Fi RX!)
 * ============================================================================ */
void nezu_ui_post_clock_link(const char *hhmm, nezu_link_mode_t link)
{
    portENTER_CRITICAL(&s_mux);
    if (hhmm && hhmm[0]) {
        strncpy(s_mb_clock, hhmm, sizeof(s_mb_clock) - 1);
        s_mb_clock[sizeof(s_mb_clock) - 1] = '\0';
    }
    s_mb_link = link;
    s_dirty |= DIRTY_CLOCK;
    portEXIT_CRITICAL(&s_mux);
}

void nezu_ui_post_power(const nezu_power_info_t *pwr)
{
    if (!pwr) return;
    portENTER_CRITICAL(&s_mux);
    s_mb_pwr = *pwr;
    s_dirty |= DIRTY_POWER;
    portEXIT_CRITICAL(&s_mux);
}

void nezu_ui_post_audio_meta(const char *title, const char *artist, const char *app,
                             bool playing, int vol, bool muted)
{
    portENTER_CRITICAL(&s_mux);
    if (title) {
        strncpy(s_mb_audio_title, title, sizeof(s_mb_audio_title) - 1);
        s_mb_audio_title[sizeof(s_mb_audio_title) - 1] = '\0';
    }
    if (artist) {
        strncpy(s_mb_audio_artist, artist, sizeof(s_mb_audio_artist) - 1);
        s_mb_audio_artist[sizeof(s_mb_audio_artist) - 1] = '\0';
    }
    if (app && app[0]) {
        strncpy(s_mb_audio_app, app, sizeof(s_mb_audio_app) - 1);
        s_mb_audio_app[sizeof(s_mb_audio_app) - 1] = '\0';
    }
    s_mb_audio_playing = playing;
    s_mb_audio_muted = muted;
    if (vol >= 0 && vol <= 100) s_mb_audio_vol = vol;
    s_dirty |= DIRTY_AUDIO;
    portEXIT_CRITICAL(&s_mux);
}

void nezu_ui_post_spectrum(const uint8_t bars[NEZU_SPECTRUM_BARS])
{
    memcpy(s_spec_target, bars, NEZU_SPECTRUM_BARS);
}

void nezu_ui_post_notif(uint32_t id, const char *app, const char *title,
                        const char *body, const char *time_str, int urgency)
{
    portENTER_CRITICAL(&s_mux);
    if (s_notif_count >= NEZU_MAX_NOTIFS) s_notif_count = NEZU_MAX_NOTIFS - 1;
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
    s_dirty |= DIRTY_NOTIFS;
    portEXIT_CRITICAL(&s_mux);
}

void nezu_ui_post_notif_dismiss(uint32_t id)
{
    portENTER_CRITICAL(&s_mux);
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
    s_dirty |= DIRTY_NOTIFS;
    portEXIT_CRITICAL(&s_mux);
}

void nezu_ui_post_ai_stream(const char *provider, nezu_ai_state_t state,
                            bool append, const char *text)
{
    (void)provider;
    portENTER_CRITICAL(&s_mux);
    s_ai_state = state;
    if (s_ai_text_buf && text) {
        size_t tlen = strlen(text);
        if (!append) {
            if (tlen >= AI_TEXT_BUF_CAP) tlen = AI_TEXT_BUF_CAP - 1;
            memcpy(s_ai_text_buf, text, tlen);
            s_ai_text_buf[tlen] = '\0';
            s_ai_text_len = tlen;
        } else if (tlen > 0 && s_ai_text_len < AI_TEXT_BUF_CAP - 1) {
            size_t avail = (AI_TEXT_BUF_CAP - 1) - s_ai_text_len;
            if (tlen > avail) tlen = avail;
            memcpy(s_ai_text_buf + s_ai_text_len, text, tlen);
            s_ai_text_len += tlen;
            s_ai_text_buf[s_ai_text_len] = '\0';
        }
    }
    s_dirty |= DIRTY_AI;
    portEXIT_CRITICAL(&s_mux);
}

void nezu_ui_post_convs(const char *provider, const nezu_conv_item_t *items, int count)
{
    (void)provider;
    if (!items) return;
    if (count > NEZU_MAX_CONVS) count = NEZU_MAX_CONVS;
    portENTER_CRITICAL(&s_mux);
    s_conv_count = count;
    if (count > 0) memcpy(s_convs, items, sizeof(nezu_conv_item_t) * count);
    s_dirty |= DIRTY_CONVS;
    portEXIT_CRITICAL(&s_mux);
}

bool nezu_ui_is_voice_listening(void)
{
    return s_ai_state == NEZU_AI_LISTENING;
}

const char *nezu_ui_active_provider(void)
{
    return s_prov_ids[s_prov_idx];
}

int nezu_ui_get_brightness(void)
{
    return s_brightness;
}
