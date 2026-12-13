#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "cJSON.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"

#include "nezu_proto.h"
#include "nezu_pmu.h"
#include "nezu_audio.h"
#include "nezu_transport.h"
#include "nezu_ui.h"

#define TAG "nezu_main"

static char s_clock_str[16] = "--:--";

/* ==================== UI -> Host Callbacks ==================== */
static void cb_media_cmd(const char *cmd, int val)
{
    char buf[96];
    snprintf(buf, sizeof(buf), "{\"cmd\":\"%s\",\"val\":%d}", cmd, val);
    nezu_transport_send_json(NEZU_MSG_MEDIA_CMD, buf);
}

static void cb_notif_ack(uint32_t id, const char *action)
{
    char buf[96];
    snprintf(buf, sizeof(buf), "{\"id\":%lu,\"action\":\"%s\"}", (unsigned long)id, action);
    nezu_transport_send_json(NEZU_MSG_NOTIF_ACK, buf);
}

static void cb_voice_ctrl(const char *cmd, const char *assistant)
{
    char buf[128];
    snprintf(buf, sizeof(buf), "{\"cmd\":\"%s\",\"assistant\":\"%s\"}", cmd, assistant);
    nezu_transport_send_json(NEZU_MSG_VOICE_CTRL, buf);
}

static void cb_task_run(const char *task_id, const char *assistant)
{
    char buf[128];
    snprintf(buf, sizeof(buf), "{\"id\":\"%s\",\"assistant\":\"%s\"}", task_id, assistant);
    nezu_transport_send_json(NEZU_MSG_TASK_RUN, buf);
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
        if (len >= NEZU_SPECTRUM_BARS) {
            nezu_ui_set_spectrum(payload);
        }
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
        nezu_ui_set_clock_and_link(s_clock_str, nezu_transport_link_mode());
        break;
    }
    case NEZU_MSG_AUDIO_META: {
        const char *title = cJSON_GetStringValue(cJSON_GetObjectItem(root, "title"));
        const char *artist = cJSON_GetStringValue(cJSON_GetObjectItem(root, "artist"));
        const char *app = cJSON_GetStringValue(cJSON_GetObjectItem(root, "app"));
        bool playing = cJSON_IsTrue(cJSON_GetObjectItem(root, "playing"));
        bool muted = cJSON_IsTrue(cJSON_GetObjectItem(root, "muted"));
        cJSON *vol = cJSON_GetObjectItem(root, "vol");
        int vol_i = cJSON_IsNumber(vol) ? vol->valueint : -1;
        nezu_ui_set_audio_meta(title ? title : "", artist ? artist : "", app ? app : "PC AUDIO",
                               playing, vol_i, muted);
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
        nezu_ui_push_notif(id, app ? app : "System", title ? title : "", body ? body : "",
                           tstr ? tstr : "", urg);
        break;
    }
    case NEZU_MSG_NOTIF_DISMISS: {
        cJSON *jid = cJSON_GetObjectItem(root, "id");
        uint32_t id = cJSON_IsNumber(jid) ? (uint32_t)jid->valuedouble : 0;
        nezu_ui_dismiss_notif(id);
        break;
    }
    case NEZU_MSG_AI_STATE: {
        const char *asst = cJSON_GetStringValue(cJSON_GetObjectItem(root, "assistant"));
        const char *st = cJSON_GetStringValue(cJSON_GetObjectItem(root, "state"));
        const char *tr = cJSON_GetStringValue(cJSON_GetObjectItem(root, "transcript"));
        const char *rep = cJSON_GetStringValue(cJSON_GetObjectItem(root, "reply"));
        nezu_ui_set_ai_state(asst, parse_ai_state(st), tr, rep);
        break;
    }
    case NEZU_MSG_TASKS_LIST: {
        cJSON *arr = cJSON_GetObjectItem(root, "tasks");
        if (cJSON_IsArray(arr)) {
            const char *ids[NEZU_MAX_TASKS] = {0};
            const char *labels[NEZU_MAX_TASKS] = {0};
            int cnt = 0;
            cJSON *item = NULL;
            cJSON_ArrayForEach(item, arr) {
                if (cnt >= NEZU_MAX_TASKS) break;
                ids[cnt] = cJSON_GetStringValue(cJSON_GetObjectItem(item, "id"));
                labels[cnt] = cJSON_GetStringValue(cJSON_GetObjectItem(item, "label"));
                cnt++;
            }
            if (cnt > 0) nezu_ui_set_tasks(ids, labels, cnt);
        }
        break;
    }
    default:
        break;
    }

    cJSON_Delete(root);
}

/* ==================== Background Tasks ==================== */
static void telemetry_task(void *arg)
{
    nezu_power_info_t pwr;
    char json[160];

    while (1) {
        nezu_pmu_read(&pwr);
        nezu_ui_set_power(&pwr);
        nezu_ui_set_clock_and_link(s_clock_str, nezu_transport_link_mode());

        snprintf(json, sizeof(json),
                 "{\"bat\":%u,\"mv\":%u,\"chg\":%d,\"vbus\":%d,\"bright\":%d,\"vol\":%d,\"wifi\":%d}",
                 pwr.bat_percent, pwr.bat_mv, pwr.charging ? 1 : 0, pwr.vbus_connected ? 1 : 0,
                 nezu_ui_get_brightness(), nezu_audio_get_volume(),
                 nezu_transport_is_wifi_enabled() ? 1 : 0);
        nezu_transport_send_json(NEZU_MSG_PONG, json);

        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}

static void voice_mic_task(void *arg)
{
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

    lv_display_t *disp = bsp_display_start();
    if (disp) {
        bsp_display_brightness_set(80);
    }

    nezu_pmu_init();
    nezu_audio_init();

    nezu_ui_callbacks_t cbs = {
        .on_media_cmd = cb_media_cmd,
        .on_notif_ack = cb_notif_ack,
        .on_voice_ctrl = cb_voice_ctrl,
        .on_task_run = cb_task_run,
        .on_brightness_changed = cb_brightness,
        .on_device_vol_changed = cb_device_vol,
        .on_wifi_toggled = cb_wifi_toggle,
        .on_reboot = cb_reboot,
    };
    nezu_ui_init(&cbs);

    nezu_transport_init(on_host_frame);

    xTaskCreatePinnedToCore(telemetry_task, "nezu_telem", 4096, NULL, 3, NULL, 0);
    xTaskCreatePinnedToCore(voice_mic_task, "nezu_mic", 4096, NULL, 5, NULL, 1);

    ESP_LOGI(TAG, "Nezu Liquid Glass firmware ready");
}
