#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "nezu_pmu.h"
#include "nezu_transport.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NEZU_SPECTRUM_BARS 16
#define NEZU_MAX_NOTIFS    12
#define NEZU_MAX_CONVS     8

typedef enum {
    NEZU_AI_IDLE = 0,
    NEZU_AI_LISTENING,
    NEZU_AI_THINKING,
    NEZU_AI_SPEAKING,
    NEZU_AI_ERROR,
} nezu_ai_state_t;

typedef struct {
    char id[80];
    char title[64];
    char age[16];
} nezu_conv_item_t;

typedef struct {
    void (*on_media_cmd)(const char *cmd, int val);
    void (*on_pc_cmd)(const char *cmd);
    void (*on_notif_ack)(uint32_t id, const char *action);
    void (*on_voice_ctrl)(const char *cmd, const char *provider, const char *conv_id, bool voice_mode);
    void (*on_conv_list_req)(const char *provider);
    void (*on_brightness_changed)(int percent);
    void (*on_device_vol_changed)(int percent);
    void (*on_wifi_toggled)(bool enable);
    void (*on_reboot)(void);
} nezu_ui_callbacks_t;

/* Must be called while holding esp_lv_adapter_lock (or before starting tasks) */
void nezu_ui_init(const nezu_ui_callbacks_t *cbs);

/* Lock-free / spinlock-safe updaters callable from ANY FreeRTOS task (zero LVGL lock waits!) */
void nezu_ui_post_clock_link(const char *hhmm, nezu_link_mode_t link);
void nezu_ui_post_power(const nezu_power_info_t *pwr);
void nezu_ui_post_audio_meta(const char *title, const char *artist, const char *app,
                             bool playing, int vol, bool muted);
void nezu_ui_post_spectrum(const uint8_t bars[NEZU_SPECTRUM_BARS]);
void nezu_ui_post_notif(uint32_t id, const char *app, const char *title,
                        const char *body, const char *time_str, int urgency);
void nezu_ui_post_notif_dismiss(uint32_t id);
void nezu_ui_post_ai_stream(const char *provider, nezu_ai_state_t state,
                            bool append, const char *text);
void nezu_ui_post_convs(const char *provider, const nezu_conv_item_t *items, int count);

bool nezu_ui_is_voice_listening(void);
const char *nezu_ui_active_provider(void);
int nezu_ui_get_brightness(void);

#ifdef __cplusplus
}
#endif
