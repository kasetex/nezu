#include "nezu_ui.h"
#include "nezu_buttons.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <ctype.h>
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "lvgl.h"

/* ============================================================================
 * Authentic Liquid Glass Aesthetic (inspired by kasetex/esp32-glass-ui)
 * - Rich 3-pass blurred purple/cobalt/magenta/teal ambient mesh in PSRAM
 * - Neutral translucent WHITE glass (12-16% opacity) + crisp white specular rim
 * - Solid pure white primary action controls with dark obsidian glyphs
 * - 2D Swipe Grid: Left/Right = Contexts, Up/Down = Sub-screens per context
 * ============================================================================ */
#define COL_WHITE         lv_color_hex(0xFFFFFF)
#define COL_DARK_INK      lv_color_hex(0x1E1E28)
#define COL_MINT          lv_color_hex(0x52F2C0)
#define COL_ROSE          lv_color_hex(0xFF5A7E)
#define COL_AMBER         lv_color_hex(0xFFBF5A)
#define AI_TEXT_BUF_CAP   16384

/* Pre-rendered PSRAM images (0ms runtime blur on Core 1!) */
static uint16_t *s_bg_default_pixels = NULL;
static uint16_t *s_bg_pixels = NULL;
static uint16_t *s_bg_work_pixels = NULL;
static lv_image_dsc_t s_bg_dsc;
static uint16_t *s_art_pixels = NULL;
static uint16_t *s_art_rx_pixels = NULL;
static lv_image_dsc_t s_art_dsc;
static volatile bool s_has_real_art = false;
static uint16_t s_art_rx_gen = 0;
static uint32_t s_art_rx_count = 0;

static nezu_ui_callbacks_t s_cbs;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

enum {
    DIRTY_CLOCK   = (1 << 0),
    DIRTY_POWER   = (1 << 1),
    DIRTY_AUDIO   = (1 << 2),
    DIRTY_NOTIFS  = (1 << 3),
    DIRTY_AI      = (1 << 4),
    DIRTY_CONVS   = (1 << 5),
    DIRTY_ART     = (1 << 6),
    DIRTY_BTN     = (1 << 7),
};

typedef struct {
    uint8_t btn;
    uint8_t evt;
} btn_ev_item_t;

static btn_ev_item_t s_btn_q[8];
static volatile uint8_t s_btn_head = 0;
static volatile uint8_t s_btn_tail = 0;

typedef struct {
    uint32_t id;
    char app[24];
    char title[48];
    char body[104];
    char time_str[12];
    int urgency;
} notif_item_t;

/* Shared lock-free mailbox */
static volatile uint32_t s_dirty = 0;
static char s_mb_clock[16] = "00:00";
static char s_mb_date[40] = "Connected over USB-C";
static nezu_link_mode_t s_mb_link = NEZU_LINK_OFFLINE;
static nezu_power_info_t s_mb_pwr;

static bool s_mb_has_media = false;
static char s_mb_audio_title[96] = "";
static char s_mb_audio_artist[96] = "";
static char s_mb_audio_album[96] = "";
static char s_mb_audio_app[24] = "PC AUDIO";
static bool s_mb_audio_playing = false;
static bool s_mb_audio_muted = false;
static int s_mb_pos_s = 0;
static int s_mb_len_s = 0;
static int s_mb_audio_vol = 60;

static uint8_t s_spec_target[NEZU_SPECTRUM_BARS];
static uint8_t s_spec_cur[NEZU_SPECTRUM_BARS];
static uint8_t s_spec_peak[NEZU_SPECTRUM_BARS];

static notif_item_t s_notifs[NEZU_MAX_NOTIFS];
static int s_notif_count = 0;

static char *s_ai_text_buf = NULL;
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
static int s_brightness = 85;
static int s_dev_vol = 70;

/* Shared Liquid Glass LVGL styles (ZERO runtime shadow blur!) */
static lv_style_t s_st_glass;
static lv_style_t s_st_glass_btn;
static lv_style_t s_st_glass_press;
static lv_style_t s_st_white_btn;
static lv_style_t s_st_white_press;

/* Top bar & 2D Carousel Grid */
static lv_obj_t *s_bg_img;
static lv_obj_t *s_lbl_clock_top;
static lv_obj_t *s_lbl_status_glyph;
static lv_obj_t *s_btn_sun;
static lv_obj_t *s_hdots[4];
static lv_obj_t *s_vdots[3];
static lv_obj_t *s_tileview;
static lv_obj_t *s_tile_map[4][3]; /* [col][row] */
static const int s_col_rows[4] = { 2, 2, 3, 2 };
static int s_cur_col = 0;
static int s_cur_row = 0;

/* Toast feedback & AMOLED sleep shield */
static lv_obj_t *s_toast_pill;
static lv_obj_t *s_toast_lbl;
static int64_t s_toast_hide_ms = 0;
static lv_obj_t *s_sleep_shield;
static bool s_screen_asleep = false;
static int s_saved_brightness = 85;
static bool s_pc_screens_off = false;

/* (0,0) Now Playing & Nothing Playing */
static lv_obj_t *s_now_playing_group;
static lv_obj_t *s_nothing_group;
static lv_obj_t *s_art_box;
static lv_obj_t *s_art_img;
static lv_obj_t *s_art_placeholder;
static lv_obj_t *s_lbl_idle_clock;
static lv_obj_t *s_lbl_idle_date;
static lv_obj_t *s_lbl_np_title;
static lv_obj_t *s_lbl_np_artist;
static lv_obj_t *s_lbl_np_album;
static lv_obj_t *s_bar_prog;
static lv_obj_t *s_lbl_pos;
static lv_obj_t *s_lbl_rem;
static lv_obj_t *s_lbl_play_ico;

/* (0,1) Audio Volume & Spectrum */
static lv_obj_t *s_spec_view;
static lv_obj_t *s_slider_pc_vol;
static lv_obj_t *s_lbl_pc_vol;
static lv_obj_t *s_btn_mute;
static lv_obj_t *s_lbl_mute;
static bool s_updating_pc_vol = false;

/* (1,0) & (1,1) Notifications */
static lv_obj_t *s_notif_top_list;
static lv_obj_t *s_lbl_notif_empty;
static lv_obj_t *s_lbl_notif_more;
static lv_obj_t *s_notif_all_list;

/* (2,0) AI Voice, (2,1) Provider & Chats, (2,2) Transcript */
static lv_obj_t *s_lbl_ai_header;
static lv_obj_t *s_btn_orb;
static uint8_t s_orb_anim_phase = 0;
static lv_obj_t *s_lbl_orb_sub;
static lv_obj_t *s_lbl_ai_preview;
static lv_obj_t *s_prov_btns[3];
static lv_obj_t *s_prov_lbls[3];
static lv_obj_t *s_conv_list;
static lv_obj_t *s_ai_scroll;
static lv_obj_t *s_lbl_ai_full;
static lv_obj_t *s_btn_vmode;
static lv_obj_t *s_lbl_vmode;
static lv_obj_t *s_btn_cancel;

/* (3,0) Brightness & PC Displays, (3,1) Battery & System */
static lv_obj_t *s_slider_bright;
static lv_obj_t *s_bright_pills[3];
static lv_obj_t *s_bright_lbls[3];
static lv_obj_t *s_lbl_bat_big;
static lv_obj_t *s_lbl_pwr_sub;
static lv_obj_t *s_lbl_bat_mv;
static lv_obj_t *s_bar_bat;
static lv_obj_t *s_slider_dev_vol;
static lv_obj_t *s_lbl_dev_vol;
static lv_obj_t *s_btn_wifi;
static lv_obj_t *s_lbl_wifi;

/* ============================================================================
 * Authentic 3-Pass Separable Box Blur Wallpaper + Cover Art (exact esp32-glass-ui)
 * ============================================================================ */
static inline uint8_t clamp_u8(int v)
{
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static inline uint16_t to_rgb565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static void box_blur_rgb(uint8_t *buf, uint8_t *tmp, int w, int h, int r)
{
    int div = 2 * r + 1;
    /* Horizontal */
    for (int y = 0; y < h; y++) {
        uint8_t *srow = buf + y * w * 3;
        uint8_t *drow = tmp + y * w * 3;
        int acc[3] = {0, 0, 0};
        for (int i = -r; i <= r; i++) {
            int cx = i < 0 ? 0 : (i >= w ? w - 1 : i);
            acc[0] += srow[cx * 3 + 0];
            acc[1] += srow[cx * 3 + 1];
            acc[2] += srow[cx * 3 + 2];
        }
        for (int x = 0; x < w; x++) {
            drow[x * 3 + 0] = (uint8_t)(acc[0] / div);
            drow[x * 3 + 1] = (uint8_t)(acc[1] / div);
            drow[x * 3 + 2] = (uint8_t)(acc[2] / div);
            int xa = x + r + 1; if (xa >= w) xa = w - 1;
            int xs = x - r;     if (xs < 0)  xs = 0;
            acc[0] += srow[xa * 3 + 0] - srow[xs * 3 + 0];
            acc[1] += srow[xa * 3 + 1] - srow[xs * 3 + 1];
            acc[2] += srow[xa * 3 + 2] - srow[xs * 3 + 2];
        }
    }
    /* Vertical */
    for (int x = 0; x < w; x++) {
        int acc[3] = {0, 0, 0};
        for (int i = -r; i <= r; i++) {
            int cy = i < 0 ? 0 : (i >= h ? h - 1 : i);
            uint8_t *p = tmp + (cy * w + x) * 3;
            acc[0] += p[0]; acc[1] += p[1]; acc[2] += p[2];
        }
        for (int y = 0; y < h; y++) {
            uint8_t *o = buf + (y * w + x) * 3;
            o[0] = (uint8_t)(acc[0] / div);
            o[1] = (uint8_t)(acc[1] / div);
            o[2] = (uint8_t)(acc[2] / div);
            int ya = y + r + 1; if (ya >= h) ya = h - 1;
            int ys = y - r;     if (ys < 0)  ys = 0;
            uint8_t *pa = tmp + (ya * w + x) * 3;
            uint8_t *ps = tmp + (ys * w + x) * 3;
            acc[0] += pa[0] - ps[0];
            acc[1] += pa[1] - ps[1];
            acc[2] += pa[2] - ps[2];
        }
    }
}

static void render_blurred_mesh_rgb565(uint16_t *dst, int dst_w, int dst_h,
                                       const int blobs[][6], int nblobs,
                                       uint8_t base_r, uint8_t base_g, uint8_t base_b,
                                       float sat, float bright, bool top_vignette)
{
    const int SW = 48, SH = 48;
    uint8_t *sm = (uint8_t *)heap_caps_malloc(SW * SH * 3, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *tm = (uint8_t *)heap_caps_malloc(SW * SH * 3, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!sm || !tm) {
        free(sm); free(tm);
        return;
    }

    for (int y = 0; y < SH; y++) {
        for (int x = 0; x < SW; x++) {
            uint8_t *p = sm + (y * SW + x) * 3;
            p[0] = base_r; p[1] = base_g; p[2] = base_b;
            for (int i = 0; i < nblobs; i++) {
                int dx = x - blobs[i][0];
                int dy = y - blobs[i][1];
                int rr = blobs[i][2];
                if (dx * dx + dy * dy <= rr * rr) {
                    p[0] = (uint8_t)blobs[i][3];
                    p[1] = (uint8_t)blobs[i][4];
                    p[2] = (uint8_t)blobs[i][5];
                }
            }
        }
    }

    /* 3-pass separable box blur -> smooth Gaussian approximation */
    for (int pass = 0; pass < 3; pass++) {
        box_blur_rgb(sm, tm, SW, SH, 6);
    }

    /* Enhance saturation & brightness like esp32-glass-ui */
    for (int i = 0; i < SW * SH; i++) {
        float r = sm[i * 3 + 0], g = sm[i * 3 + 1], b = sm[i * 3 + 2];
        float lum = 0.299f * r + 0.587f * g + 0.114f * b;
        r = (lum + (r - lum) * sat) * bright;
        g = (lum + (g - lum) * sat) * bright;
        b = (lum + (b - lum) * sat) * bright;
        sm[i * 3 + 0] = clamp_u8((int)(r + 0.5f));
        sm[i * 3 + 1] = clamp_u8((int)(g + 0.5f));
        sm[i * 3 + 2] = clamp_u8((int)(b + 0.5f));
    }

    /* Bilinear upscale SWxSH -> dst_w x dst_h with optional top vignette */
    for (int y = 0; y < dst_h; y++) {
        float fy = (float)y * (SW - 1) / (float)(dst_h - 1);
        int y0 = (int)fy;
        int y1 = (y0 + 1 < SH) ? y0 + 1 : y0;
        float wy = fy - y0;
        float vig = 1.0f;
        if (top_vignette && y < dst_h / 2) {
            float t = 1.0f - (float)y / (float)(dst_h / 2);
            vig = 1.0f - 0.28f * t;
        }
        uint16_t *row = dst + y * dst_w;
        for (int x = 0; x < dst_w; x++) {
            float fx = (float)x * (SW - 1) / (float)(dst_w - 1);
            int x0 = (int)fx;
            int x1 = (x0 + 1 < SW) ? x0 + 1 : x0;
            float wx = fx - x0;

            uint8_t *p00 = sm + (y0 * SW + x0) * 3;
            uint8_t *p10 = sm + (y0 * SW + x1) * 3;
            uint8_t *p01 = sm + (y1 * SW + x0) * 3;
            uint8_t *p11 = sm + (y1 * SW + x1) * 3;

            float w00 = (1.0f - wx) * (1.0f - wy);
            float w10 = wx * (1.0f - wy);
            float w01 = (1.0f - wx) * wy;
            float w11 = wx * wy;

            uint8_t r = clamp_u8((int)((p00[0]*w00 + p10[0]*w10 + p01[0]*w01 + p11[0]*w11) * vig));
            uint8_t g = clamp_u8((int)((p00[1]*w00 + p10[1]*w10 + p01[1]*w01 + p11[1]*w11) * vig));
            uint8_t b = clamp_u8((int)((p00[2]*w00 + p10[2]*w10 + p01[2]*w01 + p11[2]*w11) * vig));
            row[x] = to_rgb565(r, g, b);
        }
    }

    free(sm);
    free(tm);
}

static void upscale_48_to_480_rgb565(const uint8_t *sm, uint16_t *dst, bool top_vignette)
{
    const int SW = 48, SH = 48;
    const int dst_w = 480, dst_h = 480;
    for (int y = 0; y < dst_h; y++) {
        float fy = (float)y * (SW - 1) / (float)(dst_h - 1);
        int y0 = (int)fy;
        int y1 = (y0 + 1 < SH) ? y0 + 1 : y0;
        float wy = fy - y0;
        float vig = 1.0f;
        if (top_vignette && y < dst_h / 2) {
            float t = 1.0f - (float)y / (float)(dst_h / 2);
            vig = 1.0f - 0.28f * t;
        }
        uint16_t *row = dst + y * dst_w;
        for (int x = 0; x < dst_w; x++) {
            float fx = (float)x * (SW - 1) / (float)(dst_w - 1);
            int x0 = (int)fx;
            int x1 = (x0 + 1 < SW) ? x0 + 1 : x0;
            float wx = fx - x0;

            const uint8_t *p00 = sm + (y0 * SW + x0) * 3;
            const uint8_t *p10 = sm + (y0 * SW + x1) * 3;
            const uint8_t *p01 = sm + (y1 * SW + x0) * 3;
            const uint8_t *p11 = sm + (y1 * SW + x1) * 3;

            float w00 = (1.0f - wx) * (1.0f - wy);
            float w10 = wx * (1.0f - wy);
            float w01 = (1.0f - wx) * wy;
            float w11 = wx * wy;

            uint8_t r = clamp_u8((int)((p00[0]*w00 + p10[0]*w10 + p01[0]*w01 + p11[0]*w11) * vig));
            uint8_t g = clamp_u8((int)((p00[1]*w00 + p10[1]*w10 + p01[1]*w01 + p11[1]*w11) * vig));
            uint8_t b = clamp_u8((int)((p00[2]*w00 + p10[2]*w10 + p01[2]*w01 + p11[2]*w11) * vig));
            row[x] = to_rgb565(r, g, b);
        }
    }
}

/* Rebuild 480x480 ambient blurred backdrop directly from 160x160 album art (Core 0!) */
static void rebuild_bg_from_art(const uint16_t *art160)
{
    if (!art160 || !s_bg_work_pixels || !s_bg_pixels) return;
    const int SW = 48, SH = 48;
    uint8_t *sm = (uint8_t *)heap_caps_malloc(SW * SH * 3, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *tm = (uint8_t *)heap_caps_malloc(SW * SH * 3, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!sm || !tm) {
        free(sm); free(tm);
        return;
    }

    /* Downsample 160x160 RGB565 -> 48x48 RGB888 using 3x3 box averaging */
    for (int y = 0; y < SH; y++) {
        int sy0 = (y * NEZU_ART_DIM) / SH;
        for (int x = 0; x < SW; x++) {
            int sx0 = (x * NEZU_ART_DIM) / SW;
            int sr = 0, sg = 0, sb = 0, cnt = 0;
            for (int dy = 0; dy < 3; dy++) {
                int py = sy0 + dy;
                if (py >= NEZU_ART_DIM) py = NEZU_ART_DIM - 1;
                for (int dx = 0; dx < 3; dx++) {
                    int px_i = sx0 + dx;
                    if (px_i >= NEZU_ART_DIM) px_i = NEZU_ART_DIM - 1;
                    uint16_t c = art160[py * NEZU_ART_DIM + px_i];
                    sr += (c >> 8) & 0xF8;
                    sg += (c >> 3) & 0xFC;
                    sb += (c << 3) & 0xF8;
                    cnt++;
                }
            }
            uint8_t *o = sm + (y * SW + x) * 3;
            o[0] = (uint8_t)(sr / cnt);
            o[1] = (uint8_t)(sg / cnt);
            o[2] = (uint8_t)(sb / cnt);
        }
    }

    /* Exact esp32-glass-ui: 3-pass separable box blur + 1.65x saturation + 0.28x brightness */
    for (int pass = 0; pass < 3; pass++) {
        box_blur_rgb(sm, tm, SW, SH, 4);
    }
    for (int i = 0; i < SW * SH; i++) {
        float r = sm[i * 3 + 0], g = sm[i * 3 + 1], b = sm[i * 3 + 2];
        float lum = 0.299f * r + 0.587f * g + 0.114f * b;
        r = (lum + (r - lum) * 1.65f) * 0.28f;
        g = (lum + (g - lum) * 1.65f) * 0.28f;
        b = (lum + (b - lum) * 1.65f) * 0.28f;
        sm[i * 3 + 0] = clamp_u8((int)(r + 0.5f));
        sm[i * 3 + 1] = clamp_u8((int)(g + 0.5f));
        sm[i * 3 + 2] = clamp_u8((int)(b + 0.5f));
    }

    upscale_48_to_480_rgb565(sm, s_bg_work_pixels, true);
    memcpy(s_bg_pixels, s_bg_work_pixels, 480 * 480 * 2);

    free(sm);
    free(tm);
}

static void generate_visual_assets(void)
{
    /* 1. Exact kasetex/esp32-glass-ui dreamy purple/blue/magenta/teal default ambient backdrop */
    s_bg_default_pixels = (uint16_t *)heap_caps_malloc(480 * 480 * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_bg_pixels         = (uint16_t *)heap_caps_malloc(480 * 480 * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_bg_work_pixels    = (uint16_t *)heap_caps_malloc(480 * 480 * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_bg_default_pixels && s_bg_pixels) {
        static const int bg_blobs[4][6] = {
            {  9,  8, 17, 125,  58, 225 }, /* Deep violet-purple */
            { 40, 10, 15,  28, 145, 205 }, /* Ocean blue */
            { 32, 41, 17, 222,  68, 152 }, /* Warm magenta-rose */
            {  8, 42, 14,  38, 192, 172 }, /* Soft teal-mint */
        };
        render_blurred_mesh_rgb565(s_bg_default_pixels, 480, 480, bg_blobs, 4, 14, 12, 30, 1.6f, 0.36f, true);
        memcpy(s_bg_pixels, s_bg_default_pixels, 480 * 480 * 2);

        memset(&s_bg_dsc, 0, sizeof(s_bg_dsc));
        s_bg_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        s_bg_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
        s_bg_dsc.header.w = 480;
        s_bg_dsc.header.h = 480;
        s_bg_dsc.header.stride = 480 * 2;
        s_bg_dsc.data_size = 480 * 480 * 2;
        s_bg_dsc.data = (const uint8_t *)s_bg_pixels;
    }

    /* 2. Dynamic 160x160 real album art display + receive staging buffers in PSRAM */
    s_art_pixels    = (uint16_t *)heap_caps_calloc(NEZU_ART_PIXELS, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_art_rx_pixels = (uint16_t *)heap_caps_calloc(NEZU_ART_PIXELS, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_art_pixels) {
        memset(&s_art_dsc, 0, sizeof(s_art_dsc));
        s_art_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        s_art_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
        s_art_dsc.header.w = NEZU_ART_DIM;
        s_art_dsc.header.h = NEZU_ART_DIM;
        s_art_dsc.header.stride = NEZU_ART_DIM * 2;
        s_art_dsc.data_size = NEZU_ART_PIXELS * 2;
        s_art_dsc.data = (const uint8_t *)s_art_pixels;
    }
}

/* ============================================================================
 * Neutral White Translucent Liquid Glass Styles
 * ============================================================================ */
static void init_styles(void)
{
    /* Frosted translucent neutral WHITE glass panel (exact esp32-glass-ui tint!) */
    lv_style_init(&s_st_glass);
    lv_style_set_bg_color(&s_st_glass, COL_WHITE);
    lv_style_set_bg_opa(&s_st_glass, 32); /* ~12.5% white frost over rich blurred bg */
    lv_style_set_border_color(&s_st_glass, COL_WHITE);
    lv_style_set_border_opa(&s_st_glass, 95);
    lv_style_set_border_width(&s_st_glass, 1);
    lv_style_set_radius(&s_st_glass, 26);
    lv_style_set_shadow_width(&s_st_glass, 0);
    lv_style_set_pad_all(&s_st_glass, 16);

    /* Tactile frosted glass button/pill */
    lv_style_init(&s_st_glass_btn);
    lv_style_set_bg_color(&s_st_glass_btn, COL_WHITE);
    lv_style_set_bg_opa(&s_st_glass_btn, 42);
    lv_style_set_border_color(&s_st_glass_btn, COL_WHITE);
    lv_style_set_border_opa(&s_st_glass_btn, 115);
    lv_style_set_border_width(&s_st_glass_btn, 1);
    lv_style_set_radius(&s_st_glass_btn, 22);
    lv_style_set_shadow_width(&s_st_glass_btn, 0);

    /* Instant luminous white press flash */
    lv_style_init(&s_st_glass_press);
    lv_style_set_bg_color(&s_st_glass_press, COL_WHITE);
    lv_style_set_bg_opa(&s_st_glass_press, 110);
    lv_style_set_border_color(&s_st_glass_press, COL_WHITE);
    lv_style_set_border_opa(&s_st_glass_press, 230);

    /* Solid pure white primary action button (Play/Pause, active pills) */
    lv_style_init(&s_st_white_btn);
    lv_style_set_bg_color(&s_st_white_btn, COL_WHITE);
    lv_style_set_bg_opa(&s_st_white_btn, 238);
    lv_style_set_border_width(&s_st_white_btn, 0);
    lv_style_set_radius(&s_st_white_btn, LV_RADIUS_CIRCLE);
    lv_style_set_shadow_width(&s_st_white_btn, 0);

    lv_style_init(&s_st_white_press);
    lv_style_set_bg_color(&s_st_white_press, COL_WHITE);
    lv_style_set_bg_opa(&s_st_white_press, 180);
}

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

static void style_white_slider(lv_obj_t *s)
{
    lv_obj_set_style_bg_color(s, COL_WHITE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s, 60, LV_PART_MAIN);
    lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, LV_PART_MAIN);

    lv_obj_set_style_bg_color(s, COL_WHITE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s, 235, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);

    lv_obj_set_style_bg_color(s, COL_WHITE, LV_PART_KNOB);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_pad_all(s, 9, LV_PART_KNOB);
    lv_obj_set_style_shadow_width(s, 0, LV_PART_KNOB);
    lv_obj_set_ext_click_area(s, 18);

    lv_obj_add_event_cb(s, on_slider_press, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s, on_slider_release, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s, on_slider_release, LV_EVENT_PRESS_LOST, NULL);
}

/* ============================================================================
 * 2D Carousel Indicators (Top Horizontal Dots + Right Vertical Pips)
 * ============================================================================ */
static void update_nav_dots(int col, int row)
{
    s_cur_col = col;
    s_cur_row = row;

    for (int i = 0; i < 4; i++) {
        if (i == col) {
            lv_obj_set_size(s_hdots[i], 9, 9);
            lv_obj_set_style_bg_opa(s_hdots[i], LV_OPA_COVER, 0);
        } else {
            lv_obj_set_size(s_hdots[i], 6, 6);
            lv_obj_set_style_bg_opa(s_hdots[i], 90, 0);
        }
    }

    int rows = s_col_rows[col];
    for (int r = 0; r < 3; r++) {
        if (r < rows) {
            lv_obj_remove_flag(s_vdots[r], LV_OBJ_FLAG_HIDDEN);
            if (r == row) {
                lv_obj_set_size(s_vdots[r], 5, 18);
                lv_obj_set_style_bg_opa(s_vdots[r], 230, 0);
            } else {
                lv_obj_set_size(s_vdots[r], 5, 6);
                lv_obj_set_style_bg_opa(s_vdots[r], 80, 0);
            }
        } else {
            lv_obj_add_flag(s_vdots[r], LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void on_tile_changed(lv_event_t *e)
{
    (void)e;
    lv_obj_t *act = lv_tileview_get_tile_active(s_tileview);
    for (int c = 0; c < 4; c++) {
        for (int r = 0; r < s_col_rows[c]; r++) {
            if (act == s_tile_map[c][r]) {
                update_nav_dots(c, r);
                if (c == 2 && r == 1 && s_cbs.on_conv_list_req) {
                    s_cbs.on_conv_list_req(s_prov_ids[s_prov_idx]);
                }
                return;
            }
        }
    }
}

/* ============================================================================
 * Column 0: (0,0) Now Playing / Nothing Playing + (0,1) Volume & Spectrum
 * ============================================================================ */
static void on_media_btn(lv_event_t *e)
{
    const char *cmd = (const char *)lv_event_get_user_data(e);
    if (strcmp(cmd, "play_pause") == 0) {
        s_mb_audio_playing = !s_mb_audio_playing;
        lv_label_set_text(s_lbl_play_ico, s_mb_audio_playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    } else if (strcmp(cmd, "mute") == 0) {
        s_mb_audio_muted = !s_mb_audio_muted;
        lv_label_set_text(s_lbl_mute, s_mb_audio_muted ? LV_SYMBOL_MUTE "  Muted" : LV_SYMBOL_VOLUME_MAX "  Mute PC");
        lv_obj_set_style_bg_opa(s_btn_mute, s_mb_audio_muted ? 235 : 42, 0);
        lv_obj_set_style_text_color(s_lbl_mute, s_mb_audio_muted ? COL_DARK_INK : COL_WHITE, 0);
    }
    if (s_cbs.on_media_cmd) s_cbs.on_media_cmd(cmd, 0);
}

static void on_pc_vol_slider(lv_event_t *e)
{
    (void)e;
    if (s_updating_pc_vol) return;
    int v = (int)lv_slider_get_value(s_slider_pc_vol);
    lv_label_set_text_fmt(s_lbl_pc_vol, "%d%%", v);
    if (s_cbs.on_media_cmd) s_cbs.on_media_cmd("vol", v);
}

static void spectrum_draw_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t coords;
    lv_obj_get_coords(obj, &coords);

    int ix = coords.x1 + 18;
    int iy = coords.y1 + 16;
    int iw = lv_area_get_width(&coords) - 36;
    int ih = lv_area_get_height(&coords) - 32;
    int slot = iw / NEZU_SPECTRUM_BARS;
    int bw = slot - 6;
    if (bw < 8) bw = 8;

    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.radius = 6;
    dsc.bg_color = COL_WHITE;
    dsc.bg_opa = 180;
    dsc.border_width = 0;

    lv_draw_rect_dsc_t cap;
    lv_draw_rect_dsc_init(&cap);
    cap.radius = 2;
    cap.bg_color = COL_WHITE;
    cap.bg_opa = 245;

    for (int i = 0; i < NEZU_SPECTRUM_BARS; i++) {
        int h = 8 + ((int)s_spec_cur[i] * (ih - 10)) / 255;
        int x1 = ix + i * slot + 3;
        int x2 = x1 + bw - 1;
        int y2 = iy + ih - 1;
        int y1 = y2 - h;
        lv_area_t ba = { .x1 = x1, .y1 = y1, .x2 = x2, .y2 = y2 };
        lv_draw_rect(layer, &dsc, &ba);

        int ph = 8 + ((int)s_spec_peak[i] * (ih - 10)) / 255;
        int py = y2 - ph - 5;
        if (py < iy) py = iy;
        lv_area_t pa = { .x1 = x1, .y1 = py, .x2 = x2, .y2 = py + 3 };
        lv_draw_rect(layer, &cap, &pa);
    }
}

static void build_col0_now_playing(lv_obj_t *t0, lv_obj_t *t1)
{
    /* ---- (0,0) Now Playing View ---- */
    s_now_playing_group = lv_obj_create(t0);
    lv_obj_remove_style_all(s_now_playing_group);
    lv_obj_set_size(s_now_playing_group, 480, 430);
    lv_obj_set_pos(s_now_playing_group, 0, 0);

    /* Frosted Cover Art Container (162x162 rounded, inset 38px from curved edge) */
    s_art_box = lv_obj_create(s_now_playing_group);
    lv_obj_remove_style_all(s_art_box);
    lv_obj_set_size(s_art_box, 162, 162);
    lv_obj_set_pos(s_art_box, 38, 16);
    lv_obj_set_style_radius(s_art_box, 22, 0);
    lv_obj_set_style_clip_corner(s_art_box, true, 0);
    lv_obj_set_style_bg_color(s_art_box, COL_WHITE, 0);
    lv_obj_set_style_bg_opa(s_art_box, 36, 0);
    lv_obj_set_style_border_color(s_art_box, COL_WHITE, 0);
    lv_obj_set_style_border_opa(s_art_box, 175, 0);
    lv_obj_set_style_border_width(s_art_box, 1, 0);

    s_art_placeholder = lv_label_create(s_art_box);
    lv_label_set_text(s_art_placeholder, LV_SYMBOL_AUDIO);
    lv_obj_set_style_text_font(s_art_placeholder, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_art_placeholder, COL_WHITE, 0);
    lv_obj_set_style_text_opa(s_art_placeholder, 145, 0);
    lv_obj_center(s_art_placeholder);

    if (s_art_pixels) {
        s_art_img = lv_image_create(s_art_box);
        lv_image_set_src(s_art_img, &s_art_dsc);
        lv_obj_center(s_art_img);
        lv_obj_add_flag(s_art_img, LV_OBJ_FLAG_HIDDEN);
    }

    /* Track Metadata beside Cover Art */
    s_lbl_np_title = lv_label_create(s_now_playing_group);
    lv_label_set_text(s_lbl_np_title, "Midnight City");
    lv_label_set_long_mode(s_lbl_np_title, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_width(s_lbl_np_title, 226);
    lv_obj_set_pos(s_lbl_np_title, 216, 24);
    lv_obj_set_style_text_font(s_lbl_np_title, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(s_lbl_np_title, COL_WHITE, 0);

    s_lbl_np_artist = lv_label_create(s_now_playing_group);
    lv_label_set_text(s_lbl_np_artist, "Artist");
    lv_label_set_long_mode(s_lbl_np_artist, LV_LABEL_LONG_DOT);
    lv_obj_set_width(s_lbl_np_artist, 226);
    lv_obj_set_pos(s_lbl_np_artist, 216, 62);
    lv_obj_set_style_text_font(s_lbl_np_artist, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(s_lbl_np_artist, COL_WHITE, 0);
    lv_obj_set_style_text_opa(s_lbl_np_artist, 200, 0);

    s_lbl_np_album = lv_label_create(s_now_playing_group);
    lv_label_set_text(s_lbl_np_album, "");
    lv_label_set_long_mode(s_lbl_np_album, LV_LABEL_LONG_DOT);
    lv_obj_set_width(s_lbl_np_album, 226);
    lv_obj_set_pos(s_lbl_np_album, 216, 90);
    lv_obj_set_style_text_font(s_lbl_np_album, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_np_album, COL_WHITE, 0);
    lv_obj_set_style_text_opa(s_lbl_np_album, 140, 0);

    /* Sleek thin white progress bar */
    s_bar_prog = lv_bar_create(s_now_playing_group);
    lv_bar_set_range(s_bar_prog, 0, 1000);
    lv_bar_set_value(s_bar_prog, 0, LV_ANIM_OFF);
    lv_obj_set_size(s_bar_prog, 224, 6);
    lv_obj_set_pos(s_bar_prog, 216, 144);
    lv_obj_set_style_bg_color(s_bar_prog, COL_WHITE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_bar_prog, 60, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bar_prog, COL_WHITE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_bar_prog, 235, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_bar_prog, 3, LV_PART_MAIN);
    lv_obj_set_style_radius(s_bar_prog, 3, LV_PART_INDICATOR);

    s_lbl_pos = lv_label_create(s_now_playing_group);
    lv_label_set_text(s_lbl_pos, "0:00");
    lv_obj_set_pos(s_lbl_pos, 216, 158);
    lv_obj_set_style_text_font(s_lbl_pos, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_lbl_pos, COL_WHITE, 0);
    lv_obj_set_style_text_opa(s_lbl_pos, 165, 0);

    s_lbl_rem = lv_label_create(s_now_playing_group);
    lv_label_set_text(s_lbl_rem, "-0:00");
    lv_obj_align(s_lbl_rem, LV_ALIGN_TOP_RIGHT, -38, 158);
    lv_obj_set_style_text_font(s_lbl_rem, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_lbl_rem, COL_WHITE, 0);
    lv_obj_set_style_text_opa(s_lbl_rem, 165, 0);

    /* ONE Big Frosted Glass Transport Dock (rounded-corner safe!) */
    lv_obj_t *dock = lv_obj_create(s_now_playing_group);
    lv_obj_add_style(dock, &s_st_glass, 0);
    lv_obj_set_style_radius(dock, 32, 0);
    lv_obj_set_size(dock, 404, 126);
    lv_obj_align(dock, LV_ALIGN_BOTTOM_MID, 0, -48);
    lv_obj_remove_flag(dock, LV_OBJ_FLAG_SCROLLABLE);

    /* Huge Prev */
    lv_obj_t *b_prev = lv_button_create(dock);
    lv_obj_remove_style_all(b_prev);
    lv_obj_add_style(b_prev, &s_st_glass_press, LV_STATE_PRESSED);
    lv_obj_set_style_radius(b_prev, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_size(b_prev, 88, 88);
    lv_obj_align(b_prev, LV_ALIGN_LEFT_MID, 16, 0);
    lv_obj_add_event_cb(b_prev, on_media_btn, LV_EVENT_CLICKED, (void *)"prev");
    lv_obj_t *lp = lv_label_create(b_prev);
    lv_label_set_text(lp, LV_SYMBOL_PREV);
    lv_obj_set_style_text_font(lp, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(lp, COL_WHITE, 0);
    lv_obj_center(lp);

    /* Giant Pure White Play/Pause Circle (exact esp32-glass-ui!) */
    lv_obj_t *b_play = lv_button_create(dock);
    lv_obj_add_style(b_play, &s_st_white_btn, 0);
    lv_obj_add_style(b_play, &s_st_white_press, LV_STATE_PRESSED);
    lv_obj_set_size(b_play, 86, 86);
    lv_obj_center(b_play);
    lv_obj_add_event_cb(b_play, on_media_btn, LV_EVENT_CLICKED, (void *)"play_pause");
    s_lbl_play_ico = lv_label_create(b_play);
    lv_label_set_text(s_lbl_play_ico, LV_SYMBOL_PLAY);
    lv_obj_set_style_text_font(s_lbl_play_ico, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(s_lbl_play_ico, COL_DARK_INK, 0);
    lv_obj_center(s_lbl_play_ico);

    /* Huge Next */
    lv_obj_t *b_next = lv_button_create(dock);
    lv_obj_remove_style_all(b_next);
    lv_obj_add_style(b_next, &s_st_glass_press, LV_STATE_PRESSED);
    lv_obj_set_style_radius(b_next, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_size(b_next, 88, 88);
    lv_obj_align(b_next, LV_ALIGN_RIGHT_MID, -16, 0);
    lv_obj_add_event_cb(b_next, on_media_btn, LV_EVENT_CLICKED, (void *)"next");
    lv_obj_t *ln = lv_label_create(b_next);
    lv_label_set_text(ln, LV_SYMBOL_NEXT);
    lv_obj_set_style_text_font(ln, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(ln, COL_WHITE, 0);
    lv_obj_center(ln);

    /* ---- (0,0) Calm Nothing Playing Clock View (exact esp32-glass-ui!) ---- */
    s_nothing_group = lv_obj_create(t0);
    lv_obj_remove_style_all(s_nothing_group);
    lv_obj_set_size(s_nothing_group, 480, 430);
    lv_obj_set_pos(s_nothing_group, 0, 0);

    s_lbl_idle_clock = lv_label_create(s_nothing_group);
    lv_label_set_text(s_lbl_idle_clock, "00:00");
    lv_obj_set_style_text_font(s_lbl_idle_clock, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_lbl_idle_clock, COL_WHITE, 0);
    lv_obj_align(s_lbl_idle_clock, LV_ALIGN_TOP_MID, 0, 82);

    s_lbl_idle_date = lv_label_create(s_nothing_group);
    lv_label_set_text(s_lbl_idle_date, "Waiting for PC...");
    lv_obj_set_style_text_font(s_lbl_idle_date, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(s_lbl_idle_date, COL_WHITE, 0);
    lv_obj_set_style_text_opa(s_lbl_idle_date, 200, 0);
    lv_obj_align(s_lbl_idle_date, LV_ALIGN_TOP_MID, 0, 148);

    lv_obj_t *np_pill = lv_obj_create(s_nothing_group);
    lv_obj_add_style(np_pill, &s_st_glass, 0);
    lv_obj_set_style_radius(np_pill, 32, 0);
    lv_obj_set_size(np_pill, 404, 118);
    lv_obj_align(np_pill, LV_ALIGN_BOTTOM_MID, 0, -48);
    lv_obj_remove_flag(np_pill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *lnp = lv_label_create(np_pill);
    lv_label_set_text(lnp, "Nothing playing");
    lv_obj_set_style_text_font(lnp, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(lnp, COL_WHITE, 0);
    lv_obj_set_style_text_opa(lnp, 175, 0);
    lv_obj_center(lnp);

    lv_obj_t *hint0 = lv_label_create(t0);
    lv_label_set_text(hint0, LV_SYMBOL_DOWN "  Volume & Spectrum");
    lv_obj_set_style_text_font(hint0, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(hint0, COL_WHITE, 0);
    lv_obj_set_style_text_opa(hint0, 120, 0);
    lv_obj_align(hint0, LV_ALIGN_BOTTOM_MID, 0, -16);

    lv_obj_add_flag(s_now_playing_group, LV_OBJ_FLAG_HIDDEN);

    /* ---- (0,1) Swipe-Down Sub-Screen: PC Volume & Live Spectrum ---- */
    s_spec_view = lv_obj_create(t1);
    lv_obj_add_style(s_spec_view, &s_st_glass, 0);
    lv_obj_set_size(s_spec_view, 404, 166);
    lv_obj_align(s_spec_view, LV_ALIGN_TOP_MID, 0, 12);
    lv_obj_remove_flag(s_spec_view, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_spec_view, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_spec_view, spectrum_draw_cb, LV_EVENT_DRAW_POST, NULL);

    lv_obj_t *vcard = lv_obj_create(t1);
    lv_obj_add_style(vcard, &s_st_glass, 0);
    lv_obj_set_style_radius(vcard, 30, 0);
    lv_obj_set_size(vcard, 404, 192);
    lv_obj_align(vcard, LV_ALIGN_BOTTOM_MID, 0, -40);
    lv_obj_remove_flag(vcard, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *vt = lv_label_create(vcard);
    lv_label_set_text(vt, "PC Volume");
    lv_obj_set_style_text_font(vt, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(vt, COL_WHITE, 0);
    lv_obj_align(vt, LV_ALIGN_TOP_LEFT, 6, 2);

    s_lbl_pc_vol = lv_label_create(vcard);
    lv_label_set_text(s_lbl_pc_vol, "60%");
    lv_obj_set_style_text_font(s_lbl_pc_vol, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(s_lbl_pc_vol, COL_WHITE, 0);
    lv_obj_align(s_lbl_pc_vol, LV_ALIGN_TOP_RIGHT, -6, 0);

    s_slider_pc_vol = lv_slider_create(vcard);
    lv_slider_set_range(s_slider_pc_vol, 0, 100);
    lv_slider_set_value(s_slider_pc_vol, 60, LV_ANIM_OFF);
    lv_obj_set_size(s_slider_pc_vol, 356, 16);
    lv_obj_align(s_slider_pc_vol, LV_ALIGN_CENTER, 0, -6);
    style_white_slider(s_slider_pc_vol);
    lv_obj_add_event_cb(s_slider_pc_vol, on_pc_vol_slider, LV_EVENT_VALUE_CHANGED, NULL);

    s_btn_mute = lv_button_create(vcard);
    lv_obj_add_style(s_btn_mute, &s_st_glass_btn, 0);
    lv_obj_add_style(s_btn_mute, &s_st_glass_press, LV_STATE_PRESSED);
    lv_obj_set_style_radius(s_btn_mute, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_size(s_btn_mute, 210, 52);
    lv_obj_align(s_btn_mute, LV_ALIGN_BOTTOM_MID, 0, 2);
    lv_obj_add_event_cb(s_btn_mute, on_media_btn, LV_EVENT_CLICKED, (void *)"mute");
    s_lbl_mute = lv_label_create(s_btn_mute);
    lv_label_set_text(s_lbl_mute, LV_SYMBOL_VOLUME_MAX "  Mute PC");
    lv_obj_set_style_text_font(s_lbl_mute, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_mute, COL_WHITE, 0);
    lv_obj_center(s_lbl_mute);
}

/* ============================================================================
 * Column 1: (1,0) Notifications (Top 3 Glass Cards) + (1,1) Full Inbox
 * ============================================================================ */
static void rebuild_notifs(void);

static void on_notif_click(lv_event_t *e)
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
    rebuild_notifs();
}

static void on_notif_clear(lv_event_t *e)
{
    (void)e;
    portENTER_CRITICAL(&s_mux);
    s_notif_count = 0;
    portEXIT_CRITICAL(&s_mux);
    if (s_cbs.on_notif_ack) s_cbs.on_notif_ack(0, "clear_all");
    rebuild_notifs();
}

static void add_notif_card(lv_obj_t *parent, const notif_item_t *n)
{
    lv_obj_t *card = lv_obj_create(parent);
    lv_obj_add_style(card, &s_st_glass, 0);
    lv_obj_add_style(card, &s_st_glass_press, LV_STATE_PRESSED);
    lv_obj_set_style_radius(card, 22, 0);
    lv_obj_set_size(card, 404, 88);
    lv_obj_set_style_pad_hor(card, 18, 0);
    lv_obj_set_style_pad_ver(card, 9, 0);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(card, on_notif_click, LV_EVENT_CLICKED, (void *)(uintptr_t)n->id);

    char up[24];
    size_t l = strlen(n->app);
    if (l >= sizeof(up)) l = sizeof(up) - 1;
    for (size_t k = 0; k < l; k++) up[k] = (char)toupper((unsigned char)n->app[k]);
    up[l] = '\0';

    lv_obj_t *la = lv_label_create(card);
    lv_label_set_text(la, up);
    lv_obj_set_style_text_font(la, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(la, COL_WHITE, 0);
    lv_obj_set_style_text_opa(la, 155, 0);
    lv_obj_align(la, LV_ALIGN_TOP_LEFT, 0, 0);

    lv_obj_t *lt = lv_label_create(card);
    lv_label_set_text(lt, n->time_str);
    lv_obj_set_style_text_font(lt, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(lt, COL_WHITE, 0);
    lv_obj_set_style_text_opa(lt, 145, 0);
    lv_obj_align(lt, LV_ALIGN_TOP_RIGHT, 0, 0);

    lv_obj_t *ls = lv_label_create(card);
    lv_label_set_text(ls, n->title);
    lv_label_set_long_mode(ls, LV_LABEL_LONG_DOT);
    lv_obj_set_width(ls, 364);
    lv_obj_set_style_text_font(ls, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(ls, COL_WHITE, 0);
    lv_obj_align(ls, LV_ALIGN_TOP_LEFT, 0, 19);

    if (n->body[0]) {
        lv_obj_t *lb = lv_label_create(card);
        lv_label_set_text(lb, n->body);
        lv_label_set_long_mode(lb, LV_LABEL_LONG_DOT);
        lv_obj_set_width(lb, 364);
        lv_obj_set_style_text_font(lb, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(lb, COL_WHITE, 0);
        lv_obj_set_style_text_opa(lb, 185, 0);
        lv_obj_align(lb, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    }
}

static void rebuild_notifs(void)
{
    notif_item_t copy[NEZU_MAX_NOTIFS];
    int cnt = 0;
    portENTER_CRITICAL(&s_mux);
    cnt = s_notif_count;
    if (cnt > 0) memcpy(copy, s_notifs, sizeof(notif_item_t) * cnt);
    portEXIT_CRITICAL(&s_mux);

    lv_obj_clean(s_notif_top_list);
    lv_obj_clean(s_notif_all_list);

    if (cnt == 0) {
        lv_obj_remove_flag(s_lbl_notif_empty, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(s_lbl_notif_more, "");
        return;
    }
    lv_obj_add_flag(s_lbl_notif_empty, LV_OBJ_FLAG_HIDDEN);

    int show = cnt < 3 ? cnt : 3;
    for (int i = 0; i < show; i++) add_notif_card(s_notif_top_list, &copy[i]);
    for (int i = 0; i < cnt; i++)  add_notif_card(s_notif_all_list, &copy[i]);

    if (cnt > 3) {
        lv_label_set_text_fmt(s_lbl_notif_more, LV_SYMBOL_DOWN "  +%d more alerts", cnt - 3);
    } else {
        lv_label_set_text(s_lbl_notif_more, "Tap any card to dismiss");
    }
}

static void build_col1_notifs(lv_obj_t *t0, lv_obj_t *t1)
{
    /* ---- (1,0) Top 3 Notifications ---- */
    lv_obj_t *ttl = lv_label_create(t0);
    lv_label_set_text(ttl, "Notifications");
    lv_obj_set_style_text_font(ttl, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(ttl, COL_WHITE, 0);
    lv_obj_set_pos(ttl, 38, 12);

    lv_obj_t *clr = lv_button_create(t0);
    lv_obj_add_style(clr, &s_st_glass_btn, 0);
    lv_obj_add_style(clr, &s_st_glass_press, LV_STATE_PRESSED);
    lv_obj_set_style_radius(clr, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_size(clr, 92, 40);
    lv_obj_align(clr, LV_ALIGN_TOP_RIGHT, -38, 8);
    lv_obj_add_event_cb(clr, on_notif_clear, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lcl = lv_label_create(clr);
    lv_label_set_text(lcl, "Clear");
    lv_obj_set_style_text_font(lcl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(lcl, COL_WHITE, 0);
    lv_obj_center(lcl);

    s_notif_top_list = lv_obj_create(t0);
    lv_obj_remove_style_all(s_notif_top_list);
    lv_obj_set_size(s_notif_top_list, 412, 300);
    lv_obj_align(s_notif_top_list, LV_ALIGN_TOP_MID, 0, 58);
    lv_obj_set_flex_flow(s_notif_top_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_notif_top_list, 12, 0);
    lv_obj_set_style_pad_all(s_notif_top_list, 4, 0);

    s_lbl_notif_empty = lv_label_create(t0);
    lv_label_set_text(s_lbl_notif_empty, LV_SYMBOL_BELL "\n\nYou're all caught up");
    lv_obj_set_style_text_align(s_lbl_notif_empty, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_lbl_notif_empty, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_lbl_notif_empty, COL_WHITE, 0);
    lv_obj_set_style_text_opa(s_lbl_notif_empty, 185, 0);
    lv_obj_align(s_lbl_notif_empty, LV_ALIGN_CENTER, 0, 8);

    s_lbl_notif_more = lv_label_create(t0);
    lv_label_set_text(s_lbl_notif_more, "");
    lv_obj_set_style_text_font(s_lbl_notif_more, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_lbl_notif_more, COL_WHITE, 0);
    lv_obj_set_style_text_opa(s_lbl_notif_more, 140, 0);
    lv_obj_align(s_lbl_notif_more, LV_ALIGN_BOTTOM_MID, 0, -16);

    /* ---- (1,1) Full Scrollable Inbox ---- */
    lv_obj_t *t2 = lv_label_create(t1);
    lv_label_set_text(t2, "All Alerts");
    lv_obj_set_style_text_font(t2, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(t2, COL_WHITE, 0);
    lv_obj_set_pos(t2, 38, 10);

    s_notif_all_list = lv_obj_create(t1);
    lv_obj_remove_style_all(s_notif_all_list);
    lv_obj_set_size(s_notif_all_list, 412, 340);
    lv_obj_align(s_notif_all_list, LV_ALIGN_TOP_MID, 0, 46);
    lv_obj_set_flex_flow(s_notif_all_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_notif_all_list, 12, 0);
    lv_obj_set_style_pad_all(s_notif_all_list, 4, 0);
    lv_obj_add_flag(s_notif_all_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s_notif_all_list, LV_DIR_VER);
}

/* ============================================================================
 * Column 2: (2,0) AI Voice Orb | (2,1) Provider & Chats | (2,2) Long Transcript
 * ============================================================================ */
static void update_prov_pills(void)
{
    for (int i = 0; i < 3; i++) {
        if (i == s_prov_idx) {
            lv_obj_set_style_bg_opa(s_prov_btns[i], 238, 0);
            lv_obj_set_style_text_color(s_prov_lbls[i], COL_DARK_INK, 0);
        } else {
            lv_obj_set_style_bg_opa(s_prov_btns[i], 42, 0);
            lv_obj_set_style_text_color(s_prov_lbls[i], COL_WHITE, 0);
        }
    }
    lv_label_set_text_fmt(s_lbl_ai_header, "%s  ·  %s", s_prov_labels[s_prov_idx], s_active_conv_title);
}

static void on_prov_click(lv_event_t *e)
{
    s_prov_idx = (int)(intptr_t)lv_event_get_user_data(e);
    s_active_conv_id[0] = '\0';
    strncpy(s_active_conv_title, "New Chat", sizeof(s_active_conv_title) - 1);
    update_prov_pills();
    if (s_cbs.on_conv_list_req) s_cbs.on_conv_list_req(s_prov_ids[s_prov_idx]);
}

static void on_conv_select(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    portENTER_CRITICAL(&s_mux);
    if (idx >= 0 && idx < s_conv_count) {
        strncpy(s_active_conv_id, s_convs[idx].id, sizeof(s_active_conv_id) - 1);
        strncpy(s_active_conv_title, s_convs[idx].title, sizeof(s_active_conv_title) - 1);
    }
    portEXIT_CRITICAL(&s_mux);
    update_prov_pills();
    /* Glide smoothly back up to the AI Voice Orb ready to speak! */
    lv_tileview_set_tile_by_index(s_tileview, 2, 0, LV_ANIM_ON);
}

static void rebuild_conv_list(void)
{
    nezu_conv_item_t copy[NEZU_MAX_CONVS];
    int cnt = 0;
    portENTER_CRITICAL(&s_mux);
    cnt = s_conv_count;
    if (cnt > 0) memcpy(copy, s_convs, sizeof(nezu_conv_item_t) * cnt);
    portEXIT_CRITICAL(&s_mux);

    lv_obj_clean(s_conv_list);
    if (cnt == 0) {
        lv_obj_t *l = lv_label_create(s_conv_list);
        lv_label_set_text(l, "Loading existing threads from PC...");
        lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(l, COL_WHITE, 0);
        lv_obj_set_style_text_opa(l, 170, 0);
        return;
    }

    for (int i = 0; i < cnt; i++) {
        lv_obj_t *b = lv_button_create(s_conv_list);
        lv_obj_add_style(b, &s_st_glass_btn, 0);
        lv_obj_add_style(b, &s_st_glass_press, LV_STATE_PRESSED);
        lv_obj_set_size(b, 404, 58);
        lv_obj_add_event_cb(b, on_conv_select, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        lv_obj_t *t = lv_label_create(b);
        lv_label_set_text(t, copy[i].title);
        lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
        lv_obj_set_width(t, 312);
        lv_obj_set_style_text_font(t, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(t, COL_WHITE, 0);
        lv_obj_align(t, LV_ALIGN_LEFT_MID, 10, 0);

        if (copy[i].age[0]) {
            lv_obj_t *a = lv_label_create(b);
            lv_label_set_text(a, copy[i].age);
            lv_obj_set_style_text_font(a, &lv_font_montserrat_12, 0);
            lv_obj_set_style_text_color(a, COL_WHITE, 0);
            lv_obj_set_style_text_opa(a, 145, 0);
            lv_obj_align(a, LV_ALIGN_RIGHT_MID, -10, 0);
        }
    }
}

static void orb_waveform_draw_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t coords;
    lv_obj_get_coords(obj, &coords);
    int cx = (coords.x1 + coords.x2) / 2;
    int cy = (coords.y1 + coords.y2) / 2;

    /* Exact 5-bar rounded voice waveform silhouette */
    static const int base_h[5] = { 18, 36, 54, 32, 14 };
    const int bar_w = 6;
    const int step = 12;
    int x0 = cx - (2 * step) - (bar_w / 2);

    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.radius = LV_RADIUS_CIRCLE;
    dsc.border_width = 0;
    dsc.bg_opa = LV_OPA_COVER;

    nezu_ai_state_t st = s_ai_state;
    dsc.bg_color = (st == NEZU_AI_LISTENING || st == NEZU_AI_THINKING) ? COL_WHITE : COL_DARK_INK;

    for (int i = 0; i < 5; i++) {
        int h = base_h[i];
        if (st == NEZU_AI_LISTENING || st == NEZU_AI_SPEAKING) {
            float ang = (float)s_orb_anim_phase * 0.28f + (float)i * 1.15f;
            h += (int)(sinf(ang) * 14.0f);
            if (h < 10) h = 10;
            if (h > 62) h = 62;
        } else if (st == NEZU_AI_THINKING) {
            float ang = (float)s_orb_anim_phase * 0.20f - (float)i * 0.85f;
            h = 20 + (int)((sinf(ang) + 1.0f) * 14.0f);
        }
        int x1 = x0 + i * step;
        int y1 = cy - (h / 2);
        lv_area_t a = { .x1 = x1, .y1 = y1, .x2 = x1 + bar_w - 1, .y2 = y1 + h - 1 };
        lv_draw_rect(layer, &dsc, &a);
    }
}

static void apply_ai_visuals(nezu_ai_state_t st)
{
    switch (st) {
    case NEZU_AI_LISTENING:
        lv_obj_set_style_bg_color(s_btn_orb, COL_ROSE, 0);
        lv_obj_set_style_bg_opa(s_btn_orb, 235, 0);
        lv_label_set_text(s_lbl_orb_sub, "Listening · 0:00");
        lv_obj_remove_flag(s_btn_cancel, LV_OBJ_FLAG_HIDDEN);
        break;
    case NEZU_AI_THINKING:
        lv_obj_set_style_bg_color(s_btn_orb, COL_WHITE, 0);
        lv_obj_set_style_bg_opa(s_btn_orb, 90, 0);
        lv_label_set_text(s_lbl_orb_sub, "Thinking...");
        lv_obj_remove_flag(s_btn_cancel, LV_OBJ_FLAG_HIDDEN);
        break;
    case NEZU_AI_SPEAKING:
        lv_obj_set_style_bg_color(s_btn_orb, COL_MINT, 0);
        lv_obj_set_style_bg_opa(s_btn_orb, 235, 0);
        lv_label_set_text(s_lbl_orb_sub, "Speaking...");
        lv_obj_add_flag(s_btn_cancel, LV_OBJ_FLAG_HIDDEN);
        break;
    default:
        lv_obj_set_style_bg_color(s_btn_orb, COL_WHITE, 0);
        lv_obj_set_style_bg_opa(s_btn_orb, 238, 0);
        lv_label_set_text(s_lbl_orb_sub, (st == NEZU_AI_ERROR) ? "Tap to Retry" : "Tap to Speak");
        lv_obj_add_flag(s_btn_cancel, LV_OBJ_FLAG_HIDDEN);
        break;
    }
    if (s_btn_orb) lv_obj_invalidate(s_btn_orb);
}

static void on_orb_click(lv_event_t *e)
{
    (void)e;
    if (s_ai_state == NEZU_AI_LISTENING) {
        s_ai_state = NEZU_AI_THINKING;
        apply_ai_visuals(s_ai_state);
        if (s_cbs.on_voice_ctrl) {
            s_cbs.on_voice_ctrl("stop", s_prov_ids[s_prov_idx], s_active_conv_id, s_voice_mode);
        }
    } else {
        s_ai_state = NEZU_AI_LISTENING;
        s_rec_start_ms = esp_timer_get_time() / 1000;
        apply_ai_visuals(s_ai_state);
        lv_label_set_text(s_lbl_ai_preview, "Speak your full prompt, then tap again to send.");
        if (s_cbs.on_voice_ctrl) {
            s_cbs.on_voice_ctrl("start", s_prov_ids[s_prov_idx], s_active_conv_id, s_voice_mode);
        }
    }
}

static void on_vmode_click(lv_event_t *e)
{
    (void)e;
    s_voice_mode = !s_voice_mode;
    lv_label_set_text(s_lbl_vmode, s_voice_mode ? "Voice: ON" : "Text Only");
    lv_obj_set_style_bg_opa(s_btn_vmode, s_voice_mode ? 235 : 42, 0);
    lv_obj_set_style_text_color(s_lbl_vmode, s_voice_mode ? COL_DARK_INK : COL_WHITE, 0);
}

static void on_cancel_click(lv_event_t *e)
{
    (void)e;
    s_ai_state = NEZU_AI_IDLE;
    apply_ai_visuals(s_ai_state);
    if (s_cbs.on_voice_ctrl) {
        s_cbs.on_voice_ctrl("cancel", s_prov_ids[s_prov_idx], s_active_conv_id, s_voice_mode);
    }
}

static void build_col2_ai(lv_obj_t *t0, lv_obj_t *t1, lv_obj_t *t2)
{
    /* ---- (2,0) Clean AI Voice Orb Screen ---- */
    s_lbl_ai_header = lv_label_create(t0);
    lv_label_set_text(s_lbl_ai_header, "Claude  ·  New Chat");
    lv_label_set_long_mode(s_lbl_ai_header, LV_LABEL_LONG_DOT);
    lv_obj_set_width(s_lbl_ai_header, 392);
    lv_obj_set_style_text_align(s_lbl_ai_header, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_lbl_ai_header, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(s_lbl_ai_header, COL_WHITE, 0);
    lv_obj_set_style_text_opa(s_lbl_ai_header, 210, 0);
    lv_obj_align(s_lbl_ai_header, LV_ALIGN_TOP_MID, 0, 12);

    /* Outer frosted halo ring + Giant Pure White Speak Orb */
    lv_obj_t *halo = lv_obj_create(t0);
    lv_obj_add_style(halo, &s_st_glass, 0);
    lv_obj_set_style_radius(halo, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_size(halo, 166, 166);
    lv_obj_align(halo, LV_ALIGN_TOP_MID, 0, 48);
    lv_obj_remove_flag(halo, LV_OBJ_FLAG_SCROLLABLE);

    s_btn_orb = lv_button_create(halo);
    lv_obj_add_style(s_btn_orb, &s_st_white_btn, 0);
    lv_obj_add_style(s_btn_orb, &s_st_white_press, LV_STATE_PRESSED);
    lv_obj_set_size(s_btn_orb, 128, 128);
    lv_obj_center(s_btn_orb);
    lv_obj_add_event_cb(s_btn_orb, orb_waveform_draw_cb, LV_EVENT_DRAW_POST, NULL);
    lv_obj_add_event_cb(s_btn_orb, on_orb_click, LV_EVENT_CLICKED, NULL);

    s_lbl_orb_sub = lv_label_create(t0);
    lv_label_set_text(s_lbl_orb_sub, "Tap to Speak");
    lv_obj_set_style_text_font(s_lbl_orb_sub, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(s_lbl_orb_sub, COL_WHITE, 0);
    lv_obj_align(s_lbl_orb_sub, LV_ALIGN_TOP_MID, 0, 224);

    /* Calm Frosted Preview Card (rounded-corner safe!) */
    lv_obj_t *pcard = lv_obj_create(t0);
    lv_obj_add_style(pcard, &s_st_glass, 0);
    lv_obj_set_style_radius(pcard, 28, 0);
    lv_obj_set_size(pcard, 404, 98);
    lv_obj_align(pcard, LV_ALIGN_BOTTOM_MID, 0, -46);
    lv_obj_remove_flag(pcard, LV_OBJ_FLAG_SCROLLABLE);

    s_lbl_ai_preview = lv_label_create(pcard);
    lv_label_set_text(s_lbl_ai_preview, "Tap the orb for voice prompts.\nSwipe down to pick provider, chats & full text.");
    lv_obj_set_width(s_lbl_ai_preview, 366);
    lv_label_set_long_mode(s_lbl_ai_preview, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(s_lbl_ai_preview, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_ai_preview, COL_WHITE, 0);
    lv_obj_set_style_text_opa(s_lbl_ai_preview, 200, 0);
    lv_obj_center(s_lbl_ai_preview);

    lv_obj_t *h2 = lv_label_create(t0);
    lv_label_set_text(h2, LV_SYMBOL_DOWN "  Providers & Conversations");
    lv_obj_set_style_text_font(h2, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(h2, COL_WHITE, 0);
    lv_obj_set_style_text_opa(h2, 120, 0);
    lv_obj_align(h2, LV_ALIGN_BOTTOM_MID, 0, -16);

    /* ---- (2,1) Provider Switcher & Existing Conversations ---- */
    lv_obj_t *prow = lv_obj_create(t1);
    lv_obj_remove_style_all(prow);
    lv_obj_set_size(prow, 404, 54);
    lv_obj_align(prow, LV_ALIGN_TOP_MID, 0, 10);
    lv_obj_set_flex_flow(prow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(prow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    for (int i = 0; i < 3; i++) {
        lv_obj_t *b = lv_button_create(prow);
        lv_obj_add_style(b, &s_st_glass_btn, 0);
        lv_obj_add_style(b, &s_st_glass_press, LV_STATE_PRESSED);
        lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_size(b, 128, 48);
        lv_obj_add_event_cb(b, on_prov_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, s_prov_labels[i]);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
        lv_obj_center(l);
        s_prov_btns[i] = b;
        s_prov_lbls[i] = l;
    }

    s_conv_list = lv_obj_create(t1);
    lv_obj_remove_style_all(s_conv_list);
    lv_obj_set_size(s_conv_list, 412, 298);
    lv_obj_align(s_conv_list, LV_ALIGN_TOP_MID, 0, 74);
    lv_obj_set_flex_flow(s_conv_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(s_conv_list, 10, 0);
    lv_obj_set_style_pad_all(s_conv_list, 4, 0);
    lv_obj_add_flag(s_conv_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s_conv_list, LV_DIR_VER);

    lv_obj_t *h2b = lv_label_create(t1);
    lv_label_set_text(h2b, LV_SYMBOL_DOWN "  Full Transcript & Voice Mode");
    lv_obj_set_style_text_font(h2b, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(h2b, COL_WHITE, 0);
    lv_obj_set_style_text_opa(h2b, 120, 0);
    lv_obj_align(h2b, LV_ALIGN_BOTTOM_MID, 0, -16);

    update_prov_pills();

    /* ---- (2,2) Full-Screen Scrollable Long Prompt / Reply Reader ---- */
    lv_obj_t *thdr = lv_label_create(t2);
    lv_label_set_text(thdr, "Transcript");
    lv_obj_set_style_text_font(thdr, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(thdr, COL_WHITE, 0);
    lv_obj_set_pos(thdr, 38, 12);

    s_btn_vmode = lv_button_create(t2);
    lv_obj_add_style(s_btn_vmode, &s_st_white_btn, 0);
    lv_obj_set_size(s_btn_vmode, 116, 40);
    lv_obj_align(s_btn_vmode, LV_ALIGN_TOP_RIGHT, -38, 8);
    lv_obj_add_event_cb(s_btn_vmode, on_vmode_click, LV_EVENT_CLICKED, NULL);
    s_lbl_vmode = lv_label_create(s_btn_vmode);
    lv_label_set_text(s_lbl_vmode, "Voice: ON");
    lv_obj_set_style_text_font(s_lbl_vmode, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_vmode, COL_DARK_INK, 0);
    lv_obj_center(s_lbl_vmode);

    s_btn_cancel = lv_button_create(t2);
    lv_obj_add_style(s_btn_cancel, &s_st_glass_btn, 0);
    lv_obj_set_style_radius(s_btn_cancel, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_size(s_btn_cancel, 86, 40);
    lv_obj_align(s_btn_cancel, LV_ALIGN_TOP_RIGHT, -162, 8);
    lv_obj_add_event_cb(s_btn_cancel, on_cancel_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lc = lv_label_create(s_btn_cancel);
    lv_label_set_text(lc, "Cancel");
    lv_obj_set_style_text_font(lc, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lc, COL_ROSE, 0);
    lv_obj_center(lc);
    lv_obj_add_flag(s_btn_cancel, LV_OBJ_FLAG_HIDDEN);

    s_ai_scroll = lv_obj_create(t2);
    lv_obj_add_style(s_ai_scroll, &s_st_glass, 0);
    lv_obj_set_style_radius(s_ai_scroll, 28, 0);
    lv_obj_set_size(s_ai_scroll, 404, 326);
    lv_obj_align(s_ai_scroll, LV_ALIGN_TOP_MID, 0, 58);
    lv_obj_add_flag(s_ai_scroll, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s_ai_scroll, LV_DIR_VER);

    s_lbl_ai_full = lv_label_create(s_ai_scroll);
    lv_label_set_text(s_lbl_ai_full, "Long voice transcripts and full AI replies stream here.");
    lv_obj_set_width(s_lbl_ai_full, 366);
    lv_label_set_long_mode(s_lbl_ai_full, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_lbl_ai_full, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_ai_full, COL_WHITE, 0);
    lv_obj_align(s_lbl_ai_full, LV_ALIGN_TOP_LEFT, 0, 0);
}

/* ============================================================================
 * Column 3: (3,0) Brightness & PC Displays | (3,1) Battery, Speaker & System
 * ============================================================================ */
static void update_bright_pills(int pct)
{
    const int vals[3] = { 20, 50, 100 };
    for (int i = 0; i < 3; i++) {
        bool on = (abs(pct - vals[i]) <= 8);
        lv_obj_set_style_bg_opa(s_bright_pills[i], on ? 238 : 42, 0);
        lv_obj_set_style_text_color(s_bright_lbls[i], on ? COL_DARK_INK : COL_WHITE, 0);
    }
}

static void on_bright_slider(lv_event_t *e)
{
    (void)e;
    s_brightness = (int)lv_slider_get_value(s_slider_bright);
    update_bright_pills(s_brightness);
    if (s_cbs.on_brightness_changed) s_cbs.on_brightness_changed(s_brightness);
}

static void on_bright_preset(lv_event_t *e)
{
    int pct = (int)(intptr_t)lv_event_get_user_data(e);
    s_brightness = pct;
    lv_slider_set_value(s_slider_bright, pct, LV_ANIM_OFF);
    update_bright_pills(pct);
    if (s_cbs.on_brightness_changed) s_cbs.on_brightness_changed(pct);
}

static void on_pc_cmd_btn(lv_event_t *e)
{
    const char *cmd = (const char *)lv_event_get_user_data(e);
    if (s_cbs.on_pc_cmd) s_cbs.on_pc_cmd(cmd);
}

static void on_dev_vol_slider(lv_event_t *e)
{
    (void)e;
    s_dev_vol = (int)lv_slider_get_value(s_slider_dev_vol);
    lv_label_set_text_fmt(s_lbl_dev_vol, "%d%%", s_dev_vol);
    if (s_cbs.on_device_vol_changed) s_cbs.on_device_vol_changed(s_dev_vol);
}

static void on_wifi_click(lv_event_t *e)
{
    (void)e;
    bool next = !nezu_transport_is_wifi_enabled();
    if (s_cbs.on_wifi_toggled) s_cbs.on_wifi_toggled(next);
    lv_label_set_text(s_lbl_wifi, next ? "Wi-Fi: ON" : "Wi-Fi");
    lv_obj_set_style_bg_opa(s_btn_wifi, next ? 235 : 42, 0);
    lv_obj_set_style_text_color(s_lbl_wifi, next ? COL_DARK_INK : COL_WHITE, 0);
}

static void on_reboot_click(lv_event_t *e)
{
    (void)e;
    if (s_cbs.on_reboot) s_cbs.on_reboot();
}

static void build_col3_settings(lv_obj_t *t0, lv_obj_t *t1)
{
    /* ---- (3,0) Exact esp32-glass-ui Brightness Card + Giant PC Display Controls ---- */
    lv_obj_t *bcard = lv_obj_create(t0);
    lv_obj_add_style(bcard, &s_st_glass, 0);
    lv_obj_set_size(bcard, 404, 174);
    lv_obj_align(bcard, LV_ALIGN_TOP_MID, 0, 10);
    lv_obj_remove_flag(bcard, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *bt = lv_label_create(bcard);
    lv_label_set_text(bt, "Brightness");
    lv_obj_set_style_text_font(bt, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(bt, COL_WHITE, 0);
    lv_obj_align(bt, LV_ALIGN_TOP_LEFT, 6, 0);

    s_slider_bright = lv_slider_create(bcard);
    lv_slider_set_range(s_slider_bright, 12, 100);
    lv_slider_set_value(s_slider_bright, s_brightness, LV_ANIM_OFF);
    lv_obj_set_size(s_slider_bright, 356, 14);
    lv_obj_align(s_slider_bright, LV_ALIGN_CENTER, 0, -6);
    style_white_slider(s_slider_bright);
    lv_obj_add_event_cb(s_slider_bright, on_bright_slider, LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t *prow = lv_obj_create(bcard);
    lv_obj_remove_style_all(prow);
    lv_obj_set_size(prow, 364, 46);
    lv_obj_align(prow, LV_ALIGN_BOTTOM_MID, 0, 2);
    lv_obj_set_flex_flow(prow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(prow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    const char *blbls[3] = { "Night", "Dim", "Full" };
    const int bvals[3]   = { 20, 50, 100 };
    for (int i = 0; i < 3; i++) {
        lv_obj_t *p = lv_button_create(prow);
        lv_obj_add_style(p, &s_st_glass_btn, 0);
        lv_obj_add_style(p, &s_st_glass_press, LV_STATE_PRESSED);
        lv_obj_set_style_radius(p, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_size(p, 112, 42);
        lv_obj_add_event_cb(p, on_bright_preset, LV_EVENT_CLICKED, (void *)(intptr_t)bvals[i]);
        lv_obj_t *l = lv_label_create(p);
        lv_label_set_text(l, blbls[i]);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
        lv_obj_center(l);
        s_bright_pills[i] = p;
        s_bright_lbls[i] = l;
    }
    update_bright_pills(s_brightness);

    /* Linked Computer Displays Card (2 GIANT effortless glass buttons, rounded-corner safe!) */
    lv_obj_t *pcc = lv_obj_create(t0);
    lv_obj_add_style(pcc, &s_st_glass, 0);
    lv_obj_set_style_radius(pcc, 30, 0);
    lv_obj_set_size(pcc, 404, 168);
    lv_obj_align(pcc, LV_ALIGN_TOP_MID, 0, 198);
    lv_obj_remove_flag(pcc, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *pt = lv_label_create(pcc);
    lv_label_set_text(pt, "Linked Computer");
    lv_obj_set_style_text_font(pt, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(pt, COL_WHITE, 0);
    lv_obj_set_style_text_opa(pt, 210, 0);
    lv_obj_align(pt, LV_ALIGN_TOP_LEFT, 6, 0);

    lv_obj_t *b_off = lv_button_create(pcc);
    lv_obj_add_style(b_off, &s_st_white_btn, 0);
    lv_obj_add_style(b_off, &s_st_white_press, LV_STATE_PRESSED);
    lv_obj_set_style_radius(b_off, 24, 0);
    lv_obj_set_size(b_off, 176, 92);
    lv_obj_align(b_off, LV_ALIGN_BOTTOM_LEFT, 2, 0);
    lv_obj_add_event_cb(b_off, on_pc_cmd_btn, LV_EVENT_CLICKED, (void *)"screen_off");
    lv_obj_t *lo = lv_label_create(b_off);
    lv_label_set_text(lo, LV_SYMBOL_POWER "\nScreens Off");
    lv_obj_set_style_text_align(lo, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(lo, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(lo, COL_DARK_INK, 0);
    lv_obj_center(lo);

    lv_obj_t *b_wk = lv_button_create(pcc);
    lv_obj_add_style(b_wk, &s_st_glass_btn, 0);
    lv_obj_add_style(b_wk, &s_st_glass_press, LV_STATE_PRESSED);
    lv_obj_set_style_radius(b_wk, 24, 0);
    lv_obj_set_size(b_wk, 176, 92);
    lv_obj_align(b_wk, LV_ALIGN_BOTTOM_RIGHT, -2, 0);
    lv_obj_add_event_cb(b_wk, on_pc_cmd_btn, LV_EVENT_CLICKED, (void *)"screen_wake");
    lv_obj_t *lw = lv_label_create(b_wk);
    lv_label_set_text(lw, LV_SYMBOL_EYE_OPEN "\nWake PC");
    lv_obj_set_style_text_align(lw, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(lw, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(lw, COL_WHITE, 0);
    lv_obj_center(lw);

    lv_obj_t *h3 = lv_label_create(t0);
    lv_label_set_text(h3, LV_SYMBOL_DOWN "  Battery, Speaker & System");
    lv_obj_set_style_text_font(h3, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(h3, COL_WHITE, 0);
    lv_obj_set_style_text_opa(h3, 120, 0);
    lv_obj_align(h3, LV_ALIGN_BOTTOM_MID, 0, -16);

    /* ---- (3,1) Battery, Speaker Volume & System ---- */
    lv_obj_t *pwr = lv_obj_create(t1);
    lv_obj_add_style(pwr, &s_st_glass, 0);
    lv_obj_set_size(pwr, 404, 138);
    lv_obj_align(pwr, LV_ALIGN_TOP_MID, 0, 10);
    lv_obj_remove_flag(pwr, LV_OBJ_FLAG_SCROLLABLE);

    s_lbl_bat_big = lv_label_create(pwr);
    lv_label_set_text(s_lbl_bat_big, LV_SYMBOL_USB);
    lv_obj_set_style_text_font(s_lbl_bat_big, &lv_font_montserrat_36, 0);
    lv_obj_set_style_text_color(s_lbl_bat_big, COL_WHITE, 0);
    lv_obj_align(s_lbl_bat_big, LV_ALIGN_TOP_LEFT, 4, 2);

    s_lbl_pwr_sub = lv_label_create(pwr);
    lv_label_set_text(s_lbl_pwr_sub, "USB Power");
    lv_obj_set_style_text_font(s_lbl_pwr_sub, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_pwr_sub, COL_MINT, 0);
    lv_obj_align(s_lbl_pwr_sub, LV_ALIGN_TOP_RIGHT, -4, 6);

    s_lbl_bat_mv = lv_label_create(pwr);
    lv_label_set_text(s_lbl_bat_mv, "VBAT -- mV  ·  VBUS -- mV");
    lv_obj_set_style_text_font(s_lbl_bat_mv, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_bat_mv, COL_WHITE, 0);
    lv_obj_set_style_text_opa(s_lbl_bat_mv, 165, 0);
    lv_obj_align(s_lbl_bat_mv, LV_ALIGN_TOP_RIGHT, -4, 34);

    s_bar_bat = lv_bar_create(pwr);
    lv_bar_set_range(s_bar_bat, 0, 100);
    lv_bar_set_value(s_bar_bat, 100, LV_ANIM_OFF);
    lv_obj_set_size(s_bar_bat, 364, 10);
    lv_obj_align(s_bar_bat, LV_ALIGN_BOTTOM_MID, 0, -4);
    lv_obj_set_style_bg_color(s_bar_bat, COL_WHITE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s_bar_bat, 60, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bar_bat, COL_WHITE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_bar_bat, 235, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_bar_bat, 5, LV_PART_MAIN);
    lv_obj_set_style_radius(s_bar_bat, 5, LV_PART_INDICATOR);

    /* Device Speaker Volume Card */
    lv_obj_t *scard = lv_obj_create(t1);
    lv_obj_add_style(scard, &s_st_glass, 0);
    lv_obj_set_size(scard, 404, 118);
    lv_obj_align(scard, LV_ALIGN_TOP_MID, 0, 160);
    lv_obj_remove_flag(scard, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *sl = lv_label_create(scard);
    lv_label_set_text(sl, "Speaker Volume");
    lv_obj_set_style_text_font(sl, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(sl, COL_WHITE, 0);
    lv_obj_align(sl, LV_ALIGN_TOP_LEFT, 4, 0);

    s_lbl_dev_vol = lv_label_create(scard);
    lv_label_set_text(s_lbl_dev_vol, "70%");
    lv_obj_set_style_text_font(s_lbl_dev_vol, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(s_lbl_dev_vol, COL_WHITE, 0);
    lv_obj_align(s_lbl_dev_vol, LV_ALIGN_TOP_RIGHT, -4, 0);

    s_slider_dev_vol = lv_slider_create(scard);
    lv_slider_set_range(s_slider_dev_vol, 0, 100);
    lv_slider_set_value(s_slider_dev_vol, s_dev_vol, LV_ANIM_OFF);
    lv_obj_set_size(s_slider_dev_vol, 356, 14);
    lv_obj_align(s_slider_dev_vol, LV_ALIGN_BOTTOM_MID, 0, -10);
    style_white_slider(s_slider_dev_vol);
    lv_obj_add_event_cb(s_slider_dev_vol, on_dev_vol_slider, LV_EVENT_VALUE_CHANGED, NULL);

    /* 3 Big Bottom System Pills (rounded-corner safe!) */
    lv_obj_t *srow = lv_obj_create(t1);
    lv_obj_remove_style_all(srow);
    lv_obj_set_size(srow, 404, 62);
    lv_obj_align(srow, LV_ALIGN_BOTTOM_MID, 0, -40);
    lv_obj_set_flex_flow(srow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(srow, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *b_lock = lv_button_create(srow);
    lv_obj_add_style(b_lock, &s_st_glass_btn, 0);
    lv_obj_add_style(b_lock, &s_st_glass_press, LV_STATE_PRESSED);
    lv_obj_set_style_radius(b_lock, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_size(b_lock, 126, 54);
    lv_obj_add_event_cb(b_lock, on_pc_cmd_btn, LV_EVENT_CLICKED, (void *)"lock");
    lv_obj_t *ll = lv_label_create(b_lock);
    lv_label_set_text(ll, "Lock PC");
    lv_obj_set_style_text_font(ll, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(ll, COL_WHITE, 0);
    lv_obj_center(ll);

    s_btn_wifi = lv_button_create(srow);
    lv_obj_add_style(s_btn_wifi, &s_st_glass_btn, 0);
    lv_obj_add_style(s_btn_wifi, &s_st_glass_press, LV_STATE_PRESSED);
    lv_obj_set_style_radius(s_btn_wifi, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_size(s_btn_wifi, 126, 54);
    lv_obj_add_event_cb(s_btn_wifi, on_wifi_click, LV_EVENT_CLICKED, NULL);
    s_lbl_wifi = lv_label_create(s_btn_wifi);
    lv_label_set_text(s_lbl_wifi, nezu_transport_is_wifi_enabled() ? "Wi-Fi: ON" : "Wi-Fi");
    lv_obj_set_style_text_font(s_lbl_wifi, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_wifi, COL_WHITE, 0);
    lv_obj_center(s_lbl_wifi);

    lv_obj_t *b_reb = lv_button_create(srow);
    lv_obj_add_style(b_reb, &s_st_glass_btn, 0);
    lv_obj_add_style(b_reb, &s_st_glass_press, LV_STATE_PRESSED);
    lv_obj_set_style_radius(b_reb, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_size(b_reb, 126, 54);
    lv_obj_add_event_cb(b_reb, on_reboot_click, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lr = lv_label_create(b_reb);
    lv_label_set_text(lr, "Reboot");
    lv_obj_set_style_text_font(lr, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(lr, COL_ROSE, 0);
    lv_obj_center(lr);
}

/* ============================================================================
 * Top-Right esp32-glass-ui Vector Sun Icon, Clean Status Glyph & Physical Buttons
 * ============================================================================ */
static void sun_icon_draw_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t coords;
    lv_obj_get_coords(obj, &coords);
    int cx = (coords.x1 + coords.x2) / 2;
    int cy = (coords.y1 + coords.y2) / 2;

    lv_draw_rect_dsc_t disc;
    lv_draw_rect_dsc_init(&disc);
    disc.radius = LV_RADIUS_CIRCLE;
    disc.bg_color = COL_WHITE;
    disc.bg_opa = 240;
    lv_area_t ca = { .x1 = cx - 4, .y1 = cy - 4, .x2 = cx + 4, .y2 = cy + 4 };
    lv_draw_rect(layer, &disc, &ca);

    static const int8_t dx1[8] = {  0,  5,  7,  5,  0, -5, -7, -5 };
    static const int8_t dy1[8] = { -7, -5,  0,  5,  7,  5,  0, -5 };
    static const int8_t dx2[8] = {  0,  7, 10,  7,  0, -7, -10, -7 };
    static const int8_t dy2[8] = { -10, -7, 0,  7, 10,  7,  0, -7 };

    lv_draw_line_dsc_t ray;
    lv_draw_line_dsc_init(&ray);
    ray.color = COL_WHITE;
    ray.opa = 235;
    ray.width = 2;
    ray.round_start = 1;
    ray.round_end = 1;

    for (int i = 0; i < 8; i++) {
        ray.p1.x = (lv_value_precise_t)(cx + dx1[i]);
        ray.p1.y = (lv_value_precise_t)(cy + dy1[i]);
        ray.p2.x = (lv_value_precise_t)(cx + dx2[i]);
        ray.p2.y = (lv_value_precise_t)(cy + dy2[i]);
        lv_draw_line(layer, &ray);
    }
}

static void on_sun_click(lv_event_t *e)
{
    (void)e;
    int target_col = (s_cur_col == 3 && s_cur_row == 0) ? 0 : 3;
    lv_tileview_set_tile_by_index(s_tileview, target_col, 0, LV_ANIM_ON);
    update_nav_dots(target_col, 0);
}

static void show_toast(const char *msg)
{
    if (!s_toast_pill || !s_toast_lbl || !msg) return;
    lv_label_set_text(s_toast_lbl, msg);
    lv_obj_remove_flag(s_toast_pill, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_toast_pill);
    s_toast_hide_ms = esp_timer_get_time() / 1000 + 1400;
}

static void update_status_glyph(void)
{
    nezu_link_mode_t lm;
    nezu_power_info_t pwr;
    portENTER_CRITICAL(&s_mux);
    lm = s_mb_link;
    pwr = s_mb_pwr;
    portEXIT_CRITICAL(&s_mux);

    if (pwr.present && pwr.bat_connected && !pwr.vbus_connected) {
        const char *ico = LV_SYMBOL_BATTERY_EMPTY;
        if (pwr.bat_percent >= 80)      ico = LV_SYMBOL_BATTERY_FULL;
        else if (pwr.bat_percent >= 55) ico = LV_SYMBOL_BATTERY_3;
        else if (pwr.bat_percent >= 30) ico = LV_SYMBOL_BATTERY_2;
        else if (pwr.bat_percent >= 12) ico = LV_SYMBOL_BATTERY_1;
        lv_label_set_text_fmt(s_lbl_status_glyph, "%s %u%%", ico, pwr.bat_percent);
        lv_obj_set_style_text_color(s_lbl_status_glyph, pwr.bat_percent < 15 ? COL_ROSE : COL_WHITE, 0);
        lv_obj_set_style_text_opa(s_lbl_status_glyph, 200, 0);
    } else if (pwr.present && pwr.bat_connected && pwr.charging) {
        lv_label_set_text_fmt(s_lbl_status_glyph, LV_SYMBOL_CHARGE " %u%%", pwr.bat_percent);
        lv_obj_set_style_text_color(s_lbl_status_glyph, COL_MINT, 0);
        lv_obj_set_style_text_opa(s_lbl_status_glyph, 220, 0);
    } else if (lm == NEZU_LINK_WIFI) {
        lv_label_set_text(s_lbl_status_glyph, LV_SYMBOL_WIFI);
        lv_obj_set_style_text_color(s_lbl_status_glyph, COL_WHITE, 0);
        lv_obj_set_style_text_opa(s_lbl_status_glyph, 195, 0);
    } else if (lm == NEZU_LINK_USB) {
        lv_label_set_text(s_lbl_status_glyph, LV_SYMBOL_USB);
        lv_obj_set_style_text_color(s_lbl_status_glyph, COL_WHITE, 0);
        lv_obj_set_style_text_opa(s_lbl_status_glyph, 175, 0);
    } else {
        lv_label_set_text(s_lbl_status_glyph, LV_SYMBOL_USB);
        lv_obj_set_style_text_color(s_lbl_status_glyph, COL_ROSE, 0);
        lv_obj_set_style_text_opa(s_lbl_status_glyph, 130, 0);
    }
}

static void set_screen_sleep(bool asleep)
{
    if (asleep == s_screen_asleep) return;
    s_screen_asleep = asleep;
    if (asleep) {
        s_saved_brightness = s_brightness > 8 ? s_brightness : 85;
        if (s_sleep_shield) {
            lv_obj_remove_flag(s_sleep_shield, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(s_sleep_shield);
        }
        if (s_cbs.on_brightness_changed) s_cbs.on_brightness_changed(0);
    } else {
        if (s_sleep_shield) lv_obj_add_flag(s_sleep_shield, LV_OBJ_FLAG_HIDDEN);
        s_brightness = s_saved_brightness;
        if (s_cbs.on_brightness_changed) s_cbs.on_brightness_changed(s_brightness);
        show_toast("Awake");
    }
}

static void apply_brightness_val(int pct, const char *toast_msg)
{
    s_brightness = pct;
    lv_slider_set_value(s_slider_bright, pct, LV_ANIM_OFF);
    update_bright_pills(pct);
    if (s_cbs.on_brightness_changed) s_cbs.on_brightness_changed(pct);
    if (toast_msg) show_toast(toast_msg);
}

static void handle_hw_button(int btn, int evt)
{
    /* Any physical button wakes the AMOLED when sleeping */
    if (s_screen_asleep) {
        set_screen_sleep(false);
        return;
    }

    if (btn == NEZU_BTN_PWR) {
        if (evt == NEZU_BTN_EVT_SHORT) {
            set_screen_sleep(true);
        } else if (evt == NEZU_BTN_EVT_LONG) {
            show_toast("Powering Off...");
            if (s_cbs.on_power_off) s_cbs.on_power_off();
            else if (s_cbs.on_reboot) s_cbs.on_reboot();
        }
        return;
    }

    if (btn == NEZU_BTN_IO18) {
        if (evt == NEZU_BTN_EVT_SHORT) {
            /* Next main screen (left-to-right loop) */
            int nc = (s_cur_col + 1) % 4;
            lv_tileview_set_tile_by_index(s_tileview, nc, 0, LV_ANIM_ON);
            update_nav_dots(nc, 0);
            static const char *names[4] = { "Audio", "Notifications", "AI Studio", "Controls" };
            show_toast(names[nc]);
        } else if (evt == NEZU_BTN_EVT_DOUBLE) {
            /* Cycle vertical sub-screen inside current context */
            int nr = (s_cur_row + 1) % s_col_rows[s_cur_col];
            lv_tileview_set_tile_by_index(s_tileview, s_cur_col, nr, LV_ANIM_ON);
            update_nav_dots(s_cur_col, nr);
            if (s_cur_col == 2 && nr == 1 && s_cbs.on_conv_list_req) {
                s_cbs.on_conv_list_req(s_prov_ids[s_prov_idx]);
            }
        } else if (evt == NEZU_BTN_EVT_LONG) {
            /* Instant Walkie-Talkie: jump to AI Voice & toggle listening from ANY screen! */
            lv_tileview_set_tile_by_index(s_tileview, 2, 0, LV_ANIM_ON);
            update_nav_dots(2, 0);
            on_orb_click(NULL);
            show_toast(s_ai_state == NEZU_AI_LISTENING ? "Voice Listening..." : "Sending Prompt...");
        }
        return;
    }

    if (btn == NEZU_BTN_BOOT) {
        /* Contextual Primary Action per active screen */
        switch (s_cur_col) {
        case 0: /* Audio */
            if (evt == NEZU_BTN_EVT_SHORT) {
                s_mb_audio_playing = !s_mb_audio_playing;
                lv_label_set_text(s_lbl_play_ico, s_mb_audio_playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
                if (s_cbs.on_media_cmd) s_cbs.on_media_cmd("play_pause", 0);
                show_toast(s_mb_audio_playing ? "Playing" : "Paused");
            } else if (evt == NEZU_BTN_EVT_DOUBLE) {
                if (s_cbs.on_media_cmd) s_cbs.on_media_cmd("next", 0);
                show_toast("Next Track");
            } else if (evt == NEZU_BTN_EVT_LONG) {
                s_mb_audio_muted = !s_mb_audio_muted;
                if (s_cbs.on_media_cmd) s_cbs.on_media_cmd("mute", 0);
                show_toast(s_mb_audio_muted ? "PC Muted" : "PC Unmuted");
            }
            break;
        case 1: /* Notifications */
            if (evt == NEZU_BTN_EVT_SHORT) {
                uint32_t top_id = 0;
                portENTER_CRITICAL(&s_mux);
                if (s_notif_count > 0) {
                    top_id = s_notifs[0].id;
                    memmove(&s_notifs[0], &s_notifs[1], sizeof(notif_item_t) * (s_notif_count - 1));
                    s_notif_count--;
                }
                portEXIT_CRITICAL(&s_mux);
                if (top_id) {
                    if (s_cbs.on_notif_ack) s_cbs.on_notif_ack(top_id, "dismiss");
                    rebuild_notifs();
                    show_toast("Dismissed");
                } else {
                    show_toast("All Caught Up");
                }
            } else if (evt == NEZU_BTN_EVT_LONG) {
                on_notif_clear(NULL);
                show_toast("Cleared All");
            }
            break;
        case 2: /* AI Studio */
            if (evt == NEZU_BTN_EVT_SHORT) {
                on_orb_click(NULL);
                show_toast(s_ai_state == NEZU_AI_LISTENING ? "Voice Listening..." : "Sending Prompt...");
            } else if (evt == NEZU_BTN_EVT_DOUBLE) {
                s_prov_idx = (s_prov_idx + 1) % 3;
                s_active_conv_id[0] = '\0';
                strncpy(s_active_conv_title, "New Chat", sizeof(s_active_conv_title) - 1);
                update_prov_pills();
                if (s_cbs.on_conv_list_req) s_cbs.on_conv_list_req(s_prov_ids[s_prov_idx]);
                show_toast(s_prov_labels[s_prov_idx]);
            } else if (evt == NEZU_BTN_EVT_LONG) {
                on_cancel_click(NULL);
                show_toast("AI Cancelled");
            }
            break;
        case 3: /* Controls & Settings */
            if (evt == NEZU_BTN_EVT_SHORT) {
                s_pc_screens_off = !s_pc_screens_off;
                if (s_cbs.on_pc_cmd) s_cbs.on_pc_cmd(s_pc_screens_off ? "screen_off" : "screen_wake");
                show_toast(s_pc_screens_off ? "PC Screens Off" : "PC Screens On");
            } else if (evt == NEZU_BTN_EVT_DOUBLE) {
                if (s_brightness < 35)      apply_brightness_val(50, "Brightness: Dim");
                else if (s_brightness < 80) apply_brightness_val(100, "Brightness: Full");
                else                        apply_brightness_val(20, "Brightness: Night");
            } else if (evt == NEZU_BTN_EVT_LONG) {
                if (s_cbs.on_pc_cmd) s_cbs.on_pc_cmd("lock");
                show_toast("PC Locked");
            }
            break;
        default:
            break;
        }
    }
}

/* ============================================================================
 * 30 Hz Lock-Free Mailbox Consumer
 * ============================================================================ */
static void ui_tick_cb(lv_timer_t *t)
{
    (void)t;

    int64_t now_ms = esp_timer_get_time() / 1000;
    if (s_toast_hide_ms > 0 && now_ms >= s_toast_hide_ms) {
        s_toast_hide_ms = 0;
        if (s_toast_pill) lv_obj_add_flag(s_toast_pill, LV_OBJ_FLAG_HIDDEN);
    }

    /* Animate spectrum ONLY when viewing (0,1) Audio & Spectrum */
    if (!s_screen_asleep && s_cur_col == 0 && s_cur_row == 1) {
        static uint8_t ph = 0;
        ph++;
        bool moved = false;
        for (int i = 0; i < NEZU_SPECTRUM_BARS; i++) {
            uint8_t fl = (uint8_t)(10 + (((ph >> 2) + i * 3) & 7));
            uint8_t tgt = s_spec_target[i] > fl ? s_spec_target[i] : fl;
            uint8_t old = s_spec_cur[i];
            if (tgt > old) s_spec_cur[i] = (uint8_t)((old + (uint16_t)tgt * 3) / 4);
            else if (old > fl + 4) s_spec_cur[i] = (uint8_t)(old - 5);
            else s_spec_cur[i] = fl;

            if (s_spec_cur[i] >= s_spec_peak[i]) s_spec_peak[i] = s_spec_cur[i];
            else if (s_spec_peak[i] > fl + 2) s_spec_peak[i] = (uint8_t)(s_spec_peak[i] - 2);

            if (s_spec_cur[i] != old || s_spec_peak[i] > fl + 2) moved = true;
        }
        if (moved) lv_obj_invalidate(s_spec_view);
    }

    /* Live voice timer & animated 5-bar waveform on (2,0) */
    if (!s_screen_asleep && s_cur_col == 2 && s_cur_row == 0 &&
        (s_ai_state == NEZU_AI_LISTENING || s_ai_state == NEZU_AI_THINKING || s_ai_state == NEZU_AI_SPEAKING)) {
        s_orb_anim_phase++;
        if (s_btn_orb) lv_obj_invalidate(s_btn_orb);
        if (s_ai_state == NEZU_AI_LISTENING) {
            int sec = (int)((now_ms - s_rec_start_ms) / 1000);
            if (sec < 0) sec = 0;
            lv_label_set_text_fmt(s_lbl_orb_sub, "Listening · %d:%02d", sec / 60, sec % 60);
        }
    }

    uint32_t d = 0;
    portENTER_CRITICAL(&s_mux);
    d = s_dirty;
    s_dirty = 0;
    portEXIT_CRITICAL(&s_mux);
    if (!d) return;

    if (d & DIRTY_BTN) {
        while (1) {
            btn_ev_item_t ev;
            bool has = false;
            portENTER_CRITICAL(&s_mux);
            if (s_btn_tail != s_btn_head) {
                ev = s_btn_q[s_btn_tail];
                s_btn_tail = (uint8_t)((s_btn_tail + 1) & 7);
                has = true;
            }
            portEXIT_CRITICAL(&s_mux);
            if (!has) break;
            handle_hw_button(ev.btn, ev.evt);
        }
    }

    if (d & DIRTY_CLOCK) {
        char clk[16], dt[40];
        portENTER_CRITICAL(&s_mux);
        strncpy(clk, s_mb_clock, sizeof(clk));
        strncpy(dt, s_mb_date, sizeof(dt));
        portEXIT_CRITICAL(&s_mux);

        lv_label_set_text(s_lbl_clock_top, clk);
        lv_label_set_text(s_lbl_idle_clock, clk);
        lv_label_set_text(s_lbl_idle_date, dt);
        update_status_glyph();
    }

    if (d & DIRTY_POWER) {
        nezu_power_info_t pwr;
        portENTER_CRITICAL(&s_mux);
        pwr = s_mb_pwr;
        portEXIT_CRITICAL(&s_mux);

        if (!pwr.present || !pwr.bat_connected) {
            lv_label_set_text(s_lbl_bat_big, LV_SYMBOL_USB);
            lv_label_set_text(s_lbl_pwr_sub, "USB Power");
            lv_bar_set_value(s_bar_bat, 100, LV_ANIM_OFF);
        } else {
            lv_label_set_text_fmt(s_lbl_bat_big, "%u%%", pwr.bat_percent);
            lv_label_set_text(s_lbl_pwr_sub, pwr.charging ? "Charging" : (pwr.vbus_connected ? "Full / USB" : "On Battery"));
            lv_bar_set_value(s_bar_bat, pwr.bat_percent, LV_ANIM_OFF);
        }
        lv_label_set_text_fmt(s_lbl_bat_mv, "VBAT %umV · VBUS %umV", pwr.bat_mv, pwr.vbus_mv);
        update_status_glyph();
    }

    if (d & DIRTY_AUDIO) {
        bool has_media, playing, muted;
        char title[96], artist[96], album[96];
        int pos_s, len_s, vol;
        portENTER_CRITICAL(&s_mux);
        has_media = s_mb_has_media;
        playing = s_mb_audio_playing;
        muted = s_mb_audio_muted;
        strncpy(title, s_mb_audio_title, sizeof(title));
        strncpy(artist, s_mb_audio_artist, sizeof(artist));
        strncpy(album, s_mb_audio_album, sizeof(album));
        pos_s = s_mb_pos_s;
        len_s = s_mb_len_s;
        vol = s_mb_audio_vol;
        portEXIT_CRITICAL(&s_mux);

        if (has_media) {
            lv_obj_remove_flag(s_now_playing_group, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_nothing_group, LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(s_lbl_np_title, title);
            lv_label_set_text(s_lbl_np_artist, artist);
            lv_label_set_text(s_lbl_np_album, album);
            lv_label_set_text(s_lbl_play_ico, playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
            if (len_s > 0) {
                int p = (pos_s * 1000) / len_s;
                if (p < 0) p = 0;
                if (p > 1000) p = 1000;
                lv_bar_set_value(s_bar_prog, p, LV_ANIM_OFF);
                int rem = len_s - pos_s;
                if (rem < 0) rem = 0;
                lv_label_set_text_fmt(s_lbl_pos, "%d:%02d", pos_s / 60, pos_s % 60);
                lv_label_set_text_fmt(s_lbl_rem, "-%d:%02d", rem / 60, rem % 60);
            } else {
                lv_bar_set_value(s_bar_prog, 0, LV_ANIM_OFF);
                lv_label_set_text(s_lbl_pos, "");
                lv_label_set_text(s_lbl_rem, "");
            }
        } else {
            lv_obj_add_flag(s_now_playing_group, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(s_nothing_group, LV_OBJ_FLAG_HIDDEN);
            if (s_has_real_art && s_bg_default_pixels && s_bg_pixels) {
                memcpy(s_bg_pixels, s_bg_default_pixels, 480 * 480 * 2);
                s_has_real_art = false;
                if (s_bg_img) lv_obj_invalidate(s_bg_img);
            }
        }

        if (vol >= 0 && vol <= 100) {
            s_updating_pc_vol = true;
            lv_slider_set_value(s_slider_pc_vol, vol, LV_ANIM_OFF);
            lv_label_set_text_fmt(s_lbl_pc_vol, muted ? "MUTED" : "%d%%", vol);
            lv_label_set_text(s_lbl_mute, muted ? LV_SYMBOL_MUTE "  Muted" : LV_SYMBOL_VOLUME_MAX "  Mute PC");
            lv_obj_set_style_bg_opa(s_btn_mute, muted ? 235 : 42, 0);
            lv_obj_set_style_text_color(s_lbl_mute, muted ? COL_DARK_INK : COL_WHITE, 0);
            s_updating_pc_vol = false;
        }
    }

    if (d & DIRTY_ART) {
        if (s_has_real_art && s_art_img) {
            lv_obj_remove_flag(s_art_img, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_art_placeholder, LV_OBJ_FLAG_HIDDEN);
            lv_obj_invalidate(s_art_img);
        } else if (s_art_img) {
            lv_obj_add_flag(s_art_img, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(s_art_placeholder, LV_OBJ_FLAG_HIDDEN);
        }
        if (s_bg_img) lv_obj_invalidate(s_bg_img);
    }

    if (d & DIRTY_NOTIFS) rebuild_notifs();

    if (d & DIRTY_AI) {
        apply_ai_visuals(s_ai_state);
        if (s_ai_text_buf && s_ai_text_buf[0]) {
            lv_label_set_text(s_lbl_ai_full, s_ai_text_buf);
            lv_obj_scroll_to_y(s_ai_scroll, LV_COORD_MAX, LV_ANIM_OFF);
            const char *pv = s_ai_text_buf;
            if (s_ai_text_len > 140) pv = s_ai_text_buf + (s_ai_text_len - 140);
            lv_label_set_text(s_lbl_ai_preview, pv);
        }
    }

    if (d & DIRTY_CONVS) rebuild_conv_list();
}

void nezu_ui_init(const nezu_ui_callbacks_t *cbs)
{
    if (cbs) s_cbs = *cbs;

    s_ai_text_buf = (char *)heap_caps_calloc(1, AI_TEXT_BUF_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    generate_visual_assets();
    init_styles();

    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0E0C1E), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    if (s_bg_pixels) {
        s_bg_img = lv_image_create(scr);
        lv_image_set_src(s_bg_img, &s_bg_dsc);
        lv_obj_set_pos(s_bg_img, 0, 0);
        lv_obj_remove_flag(s_bg_img, LV_OBJ_FLAG_CLICKABLE);
    }

    /* Clean Minimal Top Status Bar (pulled inside rounded squircle bezel!) */
    s_lbl_clock_top = lv_label_create(scr);
    lv_label_set_text(s_lbl_clock_top, "00:00");
    lv_obj_set_style_text_font(s_lbl_clock_top, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_lbl_clock_top, COL_WHITE, 0);
    lv_obj_set_pos(s_lbl_clock_top, 58, 16);

    /* Top-center horizontal carousel dots */
    lv_obj_t *hrow = lv_obj_create(scr);
    lv_obj_remove_style_all(hrow);
    lv_obj_set_size(hrow, 84, 14);
    lv_obj_align(hrow, LV_ALIGN_TOP_MID, 0, 18);
    lv_obj_set_flex_flow(hrow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(hrow, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(hrow, 9, 0);
    lv_obj_remove_flag(hrow, LV_OBJ_FLAG_CLICKABLE);
    for (int i = 0; i < 4; i++) {
        s_hdots[i] = lv_obj_create(hrow);
        lv_obj_remove_style_all(s_hdots[i]);
        lv_obj_set_style_radius(s_hdots[i], LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(s_hdots[i], COL_WHITE, 0);
    }

    /* Top-right minimal glyph ONLY + esp32-glass-ui sun circle button (corner-safe!) */
    s_lbl_status_glyph = lv_label_create(scr);
    lv_label_set_text(s_lbl_status_glyph, LV_SYMBOL_USB);
    lv_obj_set_style_text_font(s_lbl_status_glyph, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_lbl_status_glyph, COL_WHITE, 0);
    lv_obj_set_style_text_opa(s_lbl_status_glyph, 130, 0);
    lv_obj_align(s_lbl_status_glyph, LV_ALIGN_TOP_RIGHT, -94, 17);

    s_btn_sun = lv_button_create(scr);
    lv_obj_add_style(s_btn_sun, &s_st_glass_btn, 0);
    lv_obj_add_style(s_btn_sun, &s_st_glass_press, LV_STATE_PRESSED);
    lv_obj_set_style_radius(s_btn_sun, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_size(s_btn_sun, 30, 30);
    lv_obj_align(s_btn_sun, LV_ALIGN_TOP_RIGHT, -54, 10);
    lv_obj_set_ext_click_area(s_btn_sun, 12);
    lv_obj_add_event_cb(s_btn_sun, sun_icon_draw_cb, LV_EVENT_DRAW_POST, NULL);
    lv_obj_add_event_cb(s_btn_sun, on_sun_click, LV_EVENT_CLICKED, NULL);

    /* 2D Swipeable Tileview (Left/Right = Contexts, Up/Down = Sub-pages!) */
    s_tileview = lv_tileview_create(scr);
    lv_obj_set_size(s_tileview, 480, 430);
    lv_obj_set_pos(s_tileview, 0, 50);
    lv_obj_set_style_bg_opa(s_tileview, LV_OPA_TRANSP, 0);
    lv_obj_set_scrollbar_mode(s_tileview, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_event_cb(s_tileview, on_tile_changed, LV_EVENT_VALUE_CHANGED, NULL);

    /* Register 2D tile matrix with exact directional edges */
    s_tile_map[0][0] = lv_tileview_add_tile(s_tileview, 0, 0, LV_DIR_RIGHT | LV_DIR_BOTTOM);
    s_tile_map[0][1] = lv_tileview_add_tile(s_tileview, 0, 1, LV_DIR_TOP);

    s_tile_map[1][0] = lv_tileview_add_tile(s_tileview, 1, 0, LV_DIR_LEFT | LV_DIR_RIGHT | LV_DIR_BOTTOM);
    s_tile_map[1][1] = lv_tileview_add_tile(s_tileview, 1, 1, LV_DIR_TOP);

    s_tile_map[2][0] = lv_tileview_add_tile(s_tileview, 2, 0, LV_DIR_LEFT | LV_DIR_RIGHT | LV_DIR_BOTTOM);
    s_tile_map[2][1] = lv_tileview_add_tile(s_tileview, 2, 1, LV_DIR_TOP | LV_DIR_BOTTOM);
    s_tile_map[2][2] = lv_tileview_add_tile(s_tileview, 2, 2, LV_DIR_TOP);

    s_tile_map[3][0] = lv_tileview_add_tile(s_tileview, 3, 0, LV_DIR_LEFT | LV_DIR_BOTTOM);
    s_tile_map[3][1] = lv_tileview_add_tile(s_tileview, 3, 1, LV_DIR_TOP);

    for (int c = 0; c < 4; c++) {
        for (int r = 0; r < s_col_rows[c]; r++) {
            lv_obj_set_style_bg_opa(s_tile_map[c][r], LV_OPA_TRANSP, 0);
            lv_obj_remove_flag(s_tile_map[c][r], LV_OBJ_FLAG_SCROLLABLE);
        }
    }

    build_col0_now_playing(s_tile_map[0][0], s_tile_map[0][1]);
    build_col1_notifs(s_tile_map[1][0], s_tile_map[1][1]);
    build_col2_ai(s_tile_map[2][0], s_tile_map[2][1], s_tile_map[2][2]);
    build_col3_settings(s_tile_map[3][0], s_tile_map[3][1]);

    /* Right-edge micro vertical indicator pips (shows swipe-down depth) */
    lv_obj_t *vcol = lv_obj_create(scr);
    lv_obj_remove_style_all(vcol);
    lv_obj_set_size(vcol, 8, 56);
    lv_obj_align(vcol, LV_ALIGN_RIGHT_MID, -10, 14);
    lv_obj_set_flex_flow(vcol, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(vcol, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(vcol, 6, 0);
    lv_obj_remove_flag(vcol, LV_OBJ_FLAG_CLICKABLE);
    for (int r = 0; r < 3; r++) {
        s_vdots[r] = lv_obj_create(vcol);
        lv_obj_remove_style_all(s_vdots[r]);
        lv_obj_set_style_radius(s_vdots[r], LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(s_vdots[r], COL_WHITE, 0);
    }
    update_nav_dots(0, 0);

    /* Subtle frosted feedback toast pill for hardware button actions */
    s_toast_pill = lv_obj_create(scr);
    lv_obj_add_style(s_toast_pill, &s_st_white_btn, 0);
    lv_obj_set_size(s_toast_pill, LV_SIZE_CONTENT, 40);
    lv_obj_set_style_pad_hor(s_toast_pill, 22, 0);
    lv_obj_set_style_pad_ver(s_toast_pill, 8, 0);
    lv_obj_align(s_toast_pill, LV_ALIGN_BOTTOM_MID, 0, -24);
    lv_obj_remove_flag(s_toast_pill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_toast_pill, LV_OBJ_FLAG_SCROLLABLE);
    s_toast_lbl = lv_label_create(s_toast_pill);
    lv_label_set_text(s_toast_lbl, "");
    lv_obj_set_style_text_font(s_toast_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_toast_lbl, COL_DARK_INK, 0);
    lv_obj_center(s_toast_lbl);
    lv_obj_add_flag(s_toast_pill, LV_OBJ_FLAG_HIDDEN);

    /* Full-screen AMOLED sleep shield (blocks stray taps when PWR sleeps screen) */
    s_sleep_shield = lv_obj_create(scr);
    lv_obj_remove_style_all(s_sleep_shield);
    lv_obj_set_size(s_sleep_shield, 480, 480);
    lv_obj_set_pos(s_sleep_shield, 0, 0);
    lv_obj_set_style_bg_color(s_sleep_shield, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_sleep_shield, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_sleep_shield, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_sleep_shield, LV_OBJ_FLAG_HIDDEN);

    lv_timer_create(ui_tick_cb, 33, NULL);
    lv_obj_invalidate(scr);
}

/* ============================================================================
 * Lock-Free Spinlock Post Functions
 * ============================================================================ */
void nezu_ui_post_clock_link(const char *hhmm, const char *date_str, nezu_link_mode_t link)
{
    portENTER_CRITICAL(&s_mux);
    if (hhmm && hhmm[0]) {
        strncpy(s_mb_clock, hhmm, sizeof(s_mb_clock) - 1);
        s_mb_clock[sizeof(s_mb_clock) - 1] = '\0';
    }
    if (date_str && date_str[0]) {
        strncpy(s_mb_date, date_str, sizeof(s_mb_date) - 1);
        s_mb_date[sizeof(s_mb_date) - 1] = '\0';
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

void nezu_ui_post_audio_meta(bool has_media, const char *title, const char *artist,
                             const char *album, const char *app, bool playing,
                             int pos_s, int len_s, int vol, bool muted)
{
    portENTER_CRITICAL(&s_mux);
    s_mb_has_media = has_media;
    if (title)  { strncpy(s_mb_audio_title,  title,  sizeof(s_mb_audio_title) - 1);  s_mb_audio_title[sizeof(s_mb_audio_title) - 1] = '\0'; }
    if (artist) { strncpy(s_mb_audio_artist, artist, sizeof(s_mb_audio_artist) - 1); s_mb_audio_artist[sizeof(s_mb_audio_artist) - 1] = '\0'; }
    if (album)  { strncpy(s_mb_audio_album,  album,  sizeof(s_mb_audio_album) - 1);  s_mb_audio_album[sizeof(s_mb_audio_album) - 1] = '\0'; }
    if (app && app[0]) { strncpy(s_mb_audio_app, app, sizeof(s_mb_audio_app) - 1); s_mb_audio_app[sizeof(s_mb_audio_app) - 1] = '\0'; }
    s_mb_audio_playing = playing;
    s_mb_audio_muted = muted;
    s_mb_pos_s = pos_s;
    s_mb_len_s = len_s;
    if (vol >= 0 && vol <= 100) s_mb_audio_vol = vol;
    s_dirty |= DIRTY_AUDIO;
    portEXIT_CRITICAL(&s_mux);
}

void nezu_ui_post_spectrum(const uint8_t bars[NEZU_SPECTRUM_BARS])
{
    memcpy(s_spec_target, bars, NEZU_SPECTRUM_BARS);
}

void nezu_ui_post_art_chunk(uint16_t gen, uint16_t offset_px, uint16_t count_px, const uint16_t *pixels)
{
    if (!s_art_rx_pixels || !s_art_pixels || !pixels || count_px == 0) return;
    if ((uint32_t)offset_px + count_px > NEZU_ART_PIXELS) return;

    if (gen != s_art_rx_gen) {
        s_art_rx_gen = gen;
        s_art_rx_count = 0;
    }

    memcpy(s_art_rx_pixels + offset_px, pixels, (size_t)count_px * 2);
    s_art_rx_count += count_px;

    /* When final chunk of this generation arrives, build blurred ambient bg on Core 0! */
    if (offset_px + count_px == NEZU_ART_PIXELS && s_art_rx_count >= NEZU_ART_PIXELS) {
        rebuild_bg_from_art(s_art_rx_pixels);
        memcpy(s_art_pixels, s_art_rx_pixels, NEZU_ART_PIXELS * 2);
        s_has_real_art = true;
        portENTER_CRITICAL(&s_mux);
        s_dirty |= DIRTY_ART;
        portEXIT_CRITICAL(&s_mux);
    }
}

void nezu_ui_post_art_clear(void)
{
    if (s_bg_default_pixels && s_bg_pixels) {
        memcpy(s_bg_pixels, s_bg_default_pixels, 480 * 480 * 2);
    }
    s_has_real_art = false;
    s_art_rx_gen = 0;
    s_art_rx_count = 0;
    portENTER_CRITICAL(&s_mux);
    s_dirty |= DIRTY_ART;
    portEXIT_CRITICAL(&s_mux);
}

void nezu_ui_post_hw_button(int btn, int evt)
{
    portENTER_CRITICAL(&s_mux);
    uint8_t next = (uint8_t)((s_btn_head + 1) & 7);
    if (next != s_btn_tail) {
        s_btn_q[s_btn_head].btn = (uint8_t)btn;
        s_btn_q[s_btn_head].evt = (uint8_t)evt;
        s_btn_head = next;
        s_dirty |= DIRTY_BTN;
    }
    portEXIT_CRITICAL(&s_mux);
}

void nezu_ui_post_notif(uint32_t id, const char *app, const char *title,
                        const char *body, const char *time_str, int urgency)
{
    portENTER_CRITICAL(&s_mux);
    if (s_notif_count >= NEZU_MAX_NOTIFS) s_notif_count = NEZU_MAX_NOTIFS - 1;
    if (s_notif_count > 0) memmove(&s_notifs[1], &s_notifs[0], sizeof(notif_item_t) * s_notif_count);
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
    if (id == 0) s_notif_count = 0;
    else {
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
