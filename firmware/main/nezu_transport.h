#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "nezu_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NEZU_LINK_OFFLINE = 0,
    NEZU_LINK_USB,
    NEZU_LINK_WIFI,
} nezu_link_mode_t;

esp_err_t nezu_transport_init(nezu_frame_cb_t on_frame);
esp_err_t nezu_transport_send(uint8_t msg_type, const uint8_t *payload, uint16_t len);
esp_err_t nezu_transport_send_json(uint8_t msg_type, const char *json_str);
nezu_link_mode_t nezu_transport_link_mode(void);
void nezu_transport_set_wifi_enabled(bool enable);
bool nezu_transport_is_wifi_enabled(void);

#ifdef __cplusplus
}
#endif
