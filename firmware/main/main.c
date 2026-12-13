#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "nvs_flash.h"
#include "cJSON.h"
#include "lvgl.h"
#include "esp_lv_adapter.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "bsp/touch.h"

#include "nezu_proto.h"
#include "nezu_pmu.h"
#include "nezu_buttons.h"
#include "nezu_audio.h"
#include "nezu_transport.h"
#include "nezu_ui.h"

#define TAG "nezu_main"

static char s_clock_str[16] = "00:00";
static char s_date_str[40] = "Waiting for PC...";
static bool s_dma_internal_ok = false;

/* CO5300 requires even start coordinates and odd end coordinates */
static void co5300_rounder_cb(lv_event_t *e)
{
    lv_area_t *area = (lv_area_t *)lv_event_get_param(e);
    area->x1 = (area->x1 >> 1) << 1;
    area->y1 = (area->y1 >> 1) << 1;
    area->x2 = ((area->x2 >> 1) << 1) + 1;
    area->y2 = ((area->y2 >> 1) << 1) + 1;
}

/*
 * Fast, 100% DMA-safe display init:
 * Uses 24-row strips (480 * 24 * 2 = 23,040 bytes < 32 KB SPI DMA limit!)
 * directly in internal DMA SRAM so EVERY strip flushes cleanly with ZERO
 * PSRAM bounce-buffer ESP_ERR_NO_MEM drops!
 */
static lv_display_t *init_fast_display(void)
{
    esp_lv_adapter_config_t lv_cfg = ESP_LV_ADAPTER_DEFAULT_CONFIG();
    lv_cfg.task_stack_size = 8 * 1024;
    lv_cfg.task_priority = 6;
    lv_cfg.task_core_id = 1;
    lv_cfg.task_min_delay_ms = 2;
    lv_cfg.task_max_delay_ms = 8;
    ESP_ERROR_CHECK(esp_lv_adapter_init(&lv_cfg));

    esp_lcd_panel_handle_t panel = NULL;
    esp_lcd_panel_io_handle_t io = NULL;
    const bsp_display_config_t disp_cfg = {
        .max_transfer_sz = BSP_LCD_H_RES * 32 * sizeof(uint16_t),
    };
    ESP_ERROR_CHECK(bsp_display_new(&disp_cfg, &panel, &io));

    /* Primary: double 24-row buffers in INTERNAL DMA SRAM (23 KB x 2 = 46 KB) */
    esp_lv_adapter_display_config_t reg_cfg = {
        .panel = panel,
        .panel_io = io,
        .profile = {
            .interface = ESP_LV_ADAPTER_PANEL_IF_OTHER,
            .rotation = ESP_LV_ADAPTER_ROTATE_0,
            .hor_res = BSP_LCD_H_RES,
            .ver_res = BSP_LCD_V_RES,
            .buffer_height = 24,
            .use_psram = false,
            .enable_ppa_accel = false,
            .require_double_buffer = true,
        },
        .tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_NONE,
    };

    lv_display_t *disp = esp_lv_adapter_register_display(&reg_cfg);
    if (disp) {
        s_dma_internal_ok = true;
    } else {
        /* Fallback: single 24-row buffer in internal SRAM (23 KB) */
        reg_cfg.profile.require_double_buffer = false;
        disp = esp_lv_adapter_register_display(&reg_cfg);
        if (disp) {
            s_dma_internal_ok = true;
        } else {
            /* Last resort: 24-row PSRAM buffer (still 23 KB < 32 KB DMA limit!) */
            reg_cfg.profile.use_psram = true;
            disp = esp_lv_adapter_register_display(&reg_cfg);
        }
    }
    if (!disp) return NULL;

    lv_display_add_event_cb(disp, co5300_rounder_cb, LV_EVENT_INVALIDATE_AREA, NULL);

    bsp_display_cfg_t tcfg = {
        .lv_adapter_cfg = lv_cfg,
        .rotation = ESP_LV_ADAPTER_ROTATE_0,
        .tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_NONE,
        .touch_flags = {
            .swap_xy = 1,
            .mirror_x = 0,
            .mirror_y = 1,
        },
    };
    esp_lcd_touch_handle_t tp = NULL;
    ESP_ERROR_CHECK(bsp_touch_new(&tcfg, &tp));
    const esp_lv_adapter_touch_config_t touch_cfg = ESP_LV_ADAPTER_TOUCH_DEFAULT_CONFIG(disp, tp);
    lv_indev_t *indev = esp_lv_adapter_register_touch(&touch_cfg);
    if (indev) {
        lv_indev_set_scroll_limit(indev, 24);
        lv_indev_set_scroll_throw(indev, 16);
    }

    bsp_display_brightness_set(85);
    return disp;
}

/* ==================== UI -> Host Callbacks ==================== */
static void cb_media_cmd(const char *cmd, int val)
{
    char buf[96];
    snprintf(buf, sizeof(buf), "{\"cmd\":\"%s\",\"val\":%d}", cmd, val);
    nezu_transport_send_json(NEZU_MSG_MEDIA_CMD, buf);
}

static void cb_pc_cmd(const char *cmd)
{
    char buf[96];
    snprintf(buf, sizeof(buf), "{\"cmd\":\"%s\"}", cmd);
    nezu_transport_send_json(NEZU_MSG_PC_CMD, buf);
}

static void cb_notif_ack(uint32_t id, const char *action)
{
    char buf[96];
    snprintf(buf, sizeof(buf), "{\"id\":%lu,\"action\":\"%s\"}", (unsigned long)id, action);
    nezu_transport_send_json(NEZU_MSG_NOTIF_ACK, buf);
}

static void cb_voice_ctrl(const char *cmd, const char *provider, const char *conv_id, bool voice_mode)
{
    char buf[256];
    snprintf(buf, sizeof(buf),
             "{\"cmd\":\"%s\",\"assistant\":\"%s\",\"conv_id\":\"%s\",\"voice_mode\":%s}",
             cmd, provider ? provider : "claude", conv_id ? conv_id : "",
             voice_mode ? "true" : "false");
    nezu_transport_send_json(NEZU_MSG_VOICE_CTRL, buf);
}

static void cb_conv_list_req(const char *provider)
{
    char buf[96];
    snprintf(buf, sizeof(buf), "{\"provider\":\"%s\"}", provider ? provider : "claude");
    nezu_transport_send_json(NEZU_MSG_CONV_LIST_REQ, buf);
}

static void cb_brightness(int percent)
{
    bsp_display_brightness_set(percent);
}

static void cb_device_vol(int percent)
{
    nezu_audio_set_volume(percent);
}

static void cb_wifi_toggle(bool enable)
{
    nezu_transport_set_wifi_enabled(enable);
}

static void cb_reboot(void)
{
    esp_restart();
}

static void cb_power_off(void)
{
    nezu_power_info_t pwr;
    if (nezu_pmu_read(&pwr) == ESP_OK && pwr.bat_connected && !pwr.vbus_connected) {
        bsp_display_brightness_set(0);
        nezu_pmu_power_off();
    } else {
        esp_restart();
    }
}

static void on_hw_button(nezu_hw_btn_t btn, nezu_btn_evt_t evt)
{
    nezu_ui_post_hw_button((int)btn, (int)evt);
}

/* ==================== Host -> Device Dispatch ==================== */
static nezu_ai_state_t parse_ai_state(const char *s)
{
    if (!s) return NEZU_AI_IDLE;
    if (strcmp(s, "listening") == 0) return NEZU_AI_LISTENING;
    if (strcmp(s, "thinking") == 0)  return NEZU_AI_THINKING;
    if (strcmp(s, "speaking") == 0)  return NEZU_AI_SPEAKING;
    if (strcmp(s, "error") == 0)     return NEZU_AI_ERROR;
    return NEZU_AI_IDLE;
}

static void on_host_frame(uint8_t msg_type, uint8_t seq, const uint8_t *payload, uint16_t len)
{
    (void)seq;

    if (msg_type == NEZU_MSG_AUDIO_SPECTRUM) {
        if (len >= NEZU_SPECTRUM_BARS) nezu_ui_post_spectrum(payload);
        return;
    }

    if (msg_type == NEZU_MSG_ART_CHUNK) {
        if (len >= 6) {
            uint16_t gen = (uint16_t)(payload[0] | ((uint16_t)payload[1] << 8));
            uint16_t off = (uint16_t)(payload[2] | ((uint16_t)payload[3] << 8));
            uint16_t cnt = (uint16_t)(payload[4] | ((uint16_t)payload[5] << 8));
            if ((size_t)(6 + cnt * 2) <= len) {
                nezu_ui_post_art_chunk(gen, off, cnt, (const uint16_t *)(payload + 6));
            }
        }
        return;
    }

    if (msg_type == NEZU_MSG_ART_CLEAR) {
        nezu_ui_post_art_clear();
        return;
    }

    if (msg_type == NEZU_MSG_VOICE_PCM_DOWN) {
        if (len >= 2) {
            nezu_audio_play_mono_pcm((const int16_t *)payload, len / sizeof(int16_t));
        }
        return;
    }

    cJSON *root = cJSON_ParseWithLength((const char *)payload, len);
    if (!root) return;

    switch (msg_type) {
    case NEZU_MSG_PING: {
        cJSON *t = cJSON_GetObjectItem(root, "time");
        if (cJSON_IsString(t) && t->valuestring) {
            strncpy(s_clock_str, t->valuestring, sizeof(s_clock_str) - 1);
            s_clock_str[sizeof(s_clock_str) - 1] = '\0';
        }
        cJSON *d = cJSON_GetObjectItem(root, "date");
        if (cJSON_IsString(d) && d->valuestring) {
            strncpy(s_date_str, d->valuestring, sizeof(s_date_str) - 1);
            s_date_str[sizeof(s_date_str) - 1] = '\0';
        }
        nezu_ui_post_clock_link(s_clock_str, s_date_str, nezu_transport_link_mode());
        break;
    }
    case NEZU_MSG_AUDIO_META: {
        bool has_media = cJSON_IsTrue(cJSON_GetObjectItem(root, "has_media"));
        const char *title = cJSON_GetStringValue(cJSON_GetObjectItem(root, "title"));
        const char *artist = cJSON_GetStringValue(cJSON_GetObjectItem(root, "artist"));
        const char *album = cJSON_GetStringValue(cJSON_GetObjectItem(root, "album"));
        const char *app = cJSON_GetStringValue(cJSON_GetObjectItem(root, "app"));
        bool playing = cJSON_IsTrue(cJSON_GetObjectItem(root, "playing"));
        bool muted = cJSON_IsTrue(cJSON_GetObjectItem(root, "muted"));
        cJSON *jpos = cJSON_GetObjectItem(root, "pos_s");
        cJSON *jlen = cJSON_GetObjectItem(root, "len_s");
        cJSON *vol = cJSON_GetObjectItem(root, "vol");
        int pos_s = cJSON_IsNumber(jpos) ? jpos->valueint : 0;
        int len_s = cJSON_IsNumber(jlen) ? jlen->valueint : 0;
        int vol_i = cJSON_IsNumber(vol) ? vol->valueint : -1;
        nezu_ui_post_audio_meta(has_media, title ? title : "", artist ? artist : "",
                                album ? album : "", app ? app : "PC AUDIO",
                                playing, pos_s, len_s, vol_i, muted);
        break;
    }
    case NEZU_MSG_NOTIF_PUSH: {
        cJSON *jid = cJSON_GetObjectItem(root, "id");
        cJSON *jurg = cJSON_GetObjectItem(root, "urgency");
        uint32_t id = cJSON_IsNumber(jid) ? (uint32_t)jid->valuedouble : 1;
        int urg = cJSON_IsNumber(jurg) ? jurg->valueint : 1;
        const char *app = cJSON_GetStringValue(cJSON_GetObjectItem(root, "app"));
        const char *title = cJSON_GetStringValue(cJSON_GetObjectItem(root, "title"));
        const char *body = cJSON_GetStringValue(cJSON_GetObjectItem(root, "body"));
        const char *tstr = cJSON_GetStringValue(cJSON_GetObjectItem(root, "time"));
        nezu_ui_post_notif(id, app ? app : "System", title ? title : "", body ? body : "",
                           tstr ? tstr : "", urg);
        break;
    }
    case NEZU_MSG_NOTIF_DISMISS: {
        cJSON *jid = cJSON_GetObjectItem(root, "id");
        nezu_ui_post_notif_dismiss(cJSON_IsNumber(jid) ? (uint32_t)jid->valuedouble : 0);
        break;
    }
    case NEZU_MSG_AI_STATE: {
        const char *asst = cJSON_GetStringValue(cJSON_GetObjectItem(root, "assistant"));
        const char *st = cJSON_GetStringValue(cJSON_GetObjectItem(root, "state"));
        const char *rep = cJSON_GetStringValue(cJSON_GetObjectItem(root, "reply"));
        const char *tr = cJSON_GetStringValue(cJSON_GetObjectItem(root, "transcript"));
        nezu_ui_post_ai_stream(asst, parse_ai_state(st), false, (rep && rep[0]) ? rep : (tr ? tr : ""));
        break;
    }
    case NEZU_MSG_AI_STREAM: {
        const char *asst = cJSON_GetStringValue(cJSON_GetObjectItem(root, "assistant"));
        const char *st = cJSON_GetStringValue(cJSON_GetObjectItem(root, "state"));
        bool append = cJSON_IsTrue(cJSON_GetObjectItem(root, "append"));
        const char *text = cJSON_GetStringValue(cJSON_GetObjectItem(root, "text"));
        nezu_ui_post_ai_stream(asst, parse_ai_state(st), append, text ? text : "");
        break;
    }
    case NEZU_MSG_CONV_LIST_RESP: {
        const char *prov = cJSON_GetStringValue(cJSON_GetObjectItem(root, "provider"));
        cJSON *arr = cJSON_GetObjectItem(root, "convs");
        if (cJSON_IsArray(arr)) {
            static nezu_conv_item_t items[NEZU_MAX_CONVS];
            int cnt = 0;
            cJSON *it = NULL;
            cJSON_ArrayForEach(it, arr) {
                if (cnt >= NEZU_MAX_CONVS) break;
                memset(&items[cnt], 0, sizeof(items[cnt]));
                const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(it, "id"));
                const char *title = cJSON_GetStringValue(cJSON_GetObjectItem(it, "title"));
                const char *age = cJSON_GetStringValue(cJSON_GetObjectItem(it, "age"));
                if (id) strncpy(items[cnt].id, id, sizeof(items[cnt].id) - 1);
                if (title) strncpy(items[cnt].title, title, sizeof(items[cnt].title) - 1);
                if (age) strncpy(items[cnt].age, age, sizeof(items[cnt].age) - 1);
                cnt++;
            }
            nezu_ui_post_convs(prov ? prov : "", items, cnt);
        }
        break;
    }
    default:
        break;
    }

    cJSON_Delete(root);
}

/* ==================== Background Tasks (Core 0) ==================== */
static void telemetry_task(void *arg)
{
    (void)arg;
    nezu_power_info_t pwr;
    char json[192];
    bool requested_convs = false;

    while (1) {
        nezu_pmu_read(&pwr);
        nezu_ui_post_power(&pwr);

        nezu_link_mode_t lm = nezu_transport_link_mode();
        nezu_ui_post_clock_link(s_clock_str, s_date_str, lm);

        if (lm != NEZU_LINK_OFFLINE && !requested_convs) {
            cb_conv_list_req(nezu_ui_active_provider());
            requested_convs = true;
        } else if (lm == NEZU_LINK_OFFLINE) {
            requested_convs = false;
        }

        size_t dma_free = heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        snprintf(json, sizeof(json),
                 "{\"bat\":%u,\"mv\":%u,\"chg\":%d,\"vbus\":%d,\"bright\":%d,\"vol\":%d,\"dma\":%u,\"int\":%d}",
                 pwr.bat_percent, pwr.bat_mv, pwr.charging ? 1 : 0, pwr.vbus_connected ? 1 : 0,
                 nezu_ui_get_brightness(), nezu_audio_get_volume(),
                 (unsigned)dma_free, s_dma_internal_ok ? 1 : 0);
        nezu_transport_send_json(NEZU_MSG_PONG, json);

        vTaskDelay(pdMS_TO_TICKS(1500));
    }
}

static void voice_mic_task(void *arg)
{
    (void)arg;
    static int16_t pcm[NEZU_AUDIO_CHUNK_FRAMES];

    while (1) {
        if (nezu_ui_is_voice_listening()) {
            if (nezu_audio_record_mono_pcm(pcm, NEZU_AUDIO_CHUNK_FRAMES) == ESP_OK) {
                nezu_transport_send(NEZU_MSG_VOICE_PCM_UP, (const uint8_t *)pcm, NEZU_AUDIO_CHUNK_BYTES);
            } else {
                vTaskDelay(pdMS_TO_TICKS(20));
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(40));
        }
    }
}

void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }

    /* Init display BEFORE starting LVGL task so Frame 0 is ALREADY Liquid Glass! */
    lv_display_t *disp = init_fast_display();
    nezu_pmu_init();
    nezu_audio_init();

    nezu_ui_callbacks_t cbs = {
        .on_media_cmd = cb_media_cmd,
        .on_pc_cmd = cb_pc_cmd,
        .on_notif_ack = cb_notif_ack,
        .on_voice_ctrl = cb_voice_ctrl,
        .on_conv_list_req = cb_conv_list_req,
        .on_brightness_changed = cb_brightness,
        .on_device_vol_changed = cb_device_vol,
        .on_wifi_toggled = cb_wifi_toggle,
        .on_reboot = cb_reboot,
        .on_power_off = cb_power_off,
    };

    if (disp) {
        nezu_ui_init(&cbs);
        ESP_ERROR_CHECK(esp_lv_adapter_start());
    }

    nezu_buttons_init(on_hw_button);
    nezu_transport_init(on_host_frame);

    xTaskCreatePinnedToCore(telemetry_task, "nezu_telem", 4096, NULL, 3, NULL, 0);
    xTaskCreatePinnedToCore(voice_mic_task, "nezu_mic", 4096, NULL, 5, NULL, 0);

    ESP_LOGI(TAG, "Nezu Liquid Glass v2.1 ready (int_dma=%d)", s_dma_internal_ok);
}
