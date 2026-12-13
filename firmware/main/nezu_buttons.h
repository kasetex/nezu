#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NEZU_BTN_BOOT = 0, /* Key2: GPIO0 (left top button when facing screen) */
    NEZU_BTN_PWR  = 1, /* Key1: AXP2101 PWRON (middle top button) */
    NEZU_BTN_IO18 = 2, /* Key3: GPIO18 (right top button when facing screen) */
} nezu_hw_btn_t;

typedef enum {
    NEZU_BTN_EVT_SHORT  = 0,
    NEZU_BTN_EVT_DOUBLE = 1,
    NEZU_BTN_EVT_LONG   = 2,
} nezu_btn_evt_t;

typedef void (*nezu_btn_cb_t)(nezu_hw_btn_t btn, nezu_btn_evt_t evt);

void nezu_buttons_init(nezu_btn_cb_t cb);

#ifdef __cplusplus
}
#endif
