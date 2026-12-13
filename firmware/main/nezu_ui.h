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
#define NEZU_MAX_TASKS     4

typedef enum {
    NEZU_AI_IDLE = 0,
    NEZU_AI_LISTENING,
    NEZU_AI_THINKING,
    NEZU_AI_SPEAKING,
    NEZU_AI_ERROR,
} nezu_ai_state_t;

typedef struct {
    void (*on_media_cmd)(const char *cmd, int val);
    void (*on_notif_ack)(uint32_t id, const char *action);
    void (*on_voice_ctrl)(const char *cmd, const char *assistant);
    void (*on_task_run)(const char *task_id, const char *assistant);
    void (*on_brightness_changed)(int percent);
    void (*on_device_vol_changed)(int percent);
    void (*on_wifi_toggled)(bool enable);
    void (*on_reboot)(void);
} nezu_ui_callbacks_t;

void nezu_ui_init(const nezu_ui_callbacks_t *cbs);

/* Thread-safe UI updaters (acquire bsp_display_lock internally) */
void nezu_ui_set_clock_and_link(const char *hhmm, nezu_link_mode_t link);
void nezu_ui_set_power(const nezu_power_info_t *pwr);
void nezu_ui_set_audio_meta(const char *title, const char *artist, const char *app,
                            bool playing, int vol, bool muted);
void nezu_ui_set_spectrum(const uint8_t bars[NEZU_SPECTRUM_BARS]);
void nezu_ui_push_notif(uint32_t id, const char *app, const char *title,
                        const char *body, const char *time_str, int urgency);
void nezu_ui_dismiss_notif(uint32_t id);
void nezu_ui_set_ai_state(const char *assistant, nezu_ai_state_t state,
                          const char *transcript, const char *reply);
void nezu_ui_set_tasks(const char *ids[NEZU_MAX_TASKS], const char *labels[NEZU_MAX_TASKS], int count);

bool nezu_ui_is_voice_listening(void);
const char *nezu_ui_active_assistant(void);
int nezu_ui_get_brightness(void);

#ifdef __cplusplus
}
#endif
