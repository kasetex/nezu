#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool present;
    bool vbus_connected;
    bool bat_connected;
    bool charging;
    bool discharging;
    uint8_t bat_percent;
    uint16_t bat_mv;
    uint16_t vbus_mv;
    uint16_t sys_mv;
} nezu_power_info_t;

esp_err_t nezu_pmu_init(void);
esp_err_t nezu_pmu_read(nezu_power_info_t *out);
void nezu_pmu_power_off(void);

#ifdef __cplusplus
}
#endif
