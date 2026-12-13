#include "nezu_pmu.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "driver/i2c_master.h"
#include "bsp/esp-bsp.h"

#define TAG "nezu_pmu"

#define AXP2101_ADDR         0x34
#define AXP2101_REG_STATUS1  0x00
#define AXP2101_REG_STATUS2  0x01
#define AXP2101_REG_COMM_CFG 0x10
#define AXP2101_REG_ADC_EN   0x30
#define AXP2101_REG_VBAT_H   0x34
#define AXP2101_REG_VBUS_H   0x38
#define AXP2101_REG_VSYS_H   0x3A
#define AXP2101_REG_INTEN2   0x41
#define AXP2101_REG_INTSTS2  0x49
#define AXP2101_REG_BAT_PCT  0xA4

#define AXP2101_IRQ_PKEY_LONG  (1u << 2)
#define AXP2101_IRQ_PKEY_SHORT (1u << 3)

static i2c_master_dev_handle_t s_pmu_dev = NULL;
static SemaphoreHandle_t s_pmu_mtx = NULL;

static esp_err_t reg_read(uint8_t reg, uint8_t *buf, size_t len)
{
    if (!s_pmu_dev) return ESP_ERR_INVALID_STATE;
    if (s_pmu_mtx) xSemaphoreTake(s_pmu_mtx, pdMS_TO_TICKS(150));
    esp_err_t err = i2c_master_transmit_receive(s_pmu_dev, &reg, 1, buf, len, 100);
    if (s_pmu_mtx) xSemaphoreGive(s_pmu_mtx);
    return err;
}

static esp_err_t reg_write(uint8_t reg, uint8_t val)
{
    if (!s_pmu_dev) return ESP_ERR_INVALID_STATE;
    uint8_t tx[2] = { reg, val };
    if (s_pmu_mtx) xSemaphoreTake(s_pmu_mtx, pdMS_TO_TICKS(150));
    esp_err_t err = i2c_master_transmit(s_pmu_dev, tx, sizeof(tx), 100);
    if (s_pmu_mtx) xSemaphoreGive(s_pmu_mtx);
    return err;
}

esp_err_t nezu_pmu_init(void)
{
    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (!bus) {
        ESP_LOGW(TAG, "BSP I2C bus handle not ready");
        return ESP_ERR_INVALID_STATE;
    }

    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = AXP2101_ADDR,
        .scl_speed_hz = 400000,
    };
    esp_err_t err = i2c_master_bus_add_device(bus, &cfg, &s_pmu_dev);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to attach AXP2101: %s", esp_err_to_name(err));
        return err;
    }

    if (!s_pmu_mtx) s_pmu_mtx = xSemaphoreCreateMutex();

    /* Enable VBAT, VBUS, VSYS, and Die-Temp ADC measurements; disable TS pin (no NTC on board) */
    uint8_t adc_en = 0;
    if (reg_read(AXP2101_REG_ADC_EN, &adc_en, 1) == ESP_OK) {
        adc_en |= 0x0D;  /* VBAT (bit0) | VBUS (bit2) | VSYS (bit3) */
        adc_en &= ~0x02; /* Disable TS pin measurement */
        reg_write(AXP2101_REG_ADC_EN, adc_en);
    }

    /* Enable PWR key short/long press IRQ latches and clear stale flags */
    uint8_t ie2 = 0;
    if (reg_read(AXP2101_REG_INTEN2, &ie2, 1) == ESP_OK) {
        reg_write(AXP2101_REG_INTEN2, ie2 | AXP2101_IRQ_PKEY_SHORT | AXP2101_IRQ_PKEY_LONG);
    }
    reg_write(AXP2101_REG_INTSTS2, 0xFF);

    ESP_LOGI(TAG, "AXP2101 initialized");
    return ESP_OK;
}

esp_err_t nezu_pmu_read(nezu_power_info_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!s_pmu_dev) return ESP_ERR_INVALID_STATE;

    uint8_t st[2] = {0};
    if (reg_read(AXP2101_REG_STATUS1, st, 2) != ESP_OK) {
        return ESP_FAIL;
    }

    out->present = true;
    out->vbus_connected = (st[0] & (1 << 5)) != 0;
    out->bat_connected = (st[0] & (1 << 3)) != 0;

    uint8_t dir = (st[1] >> 5) & 0x03;
    out->charging = (dir == 0x01);
    out->discharging = (dir == 0x02);

    uint8_t pct = 0;
    if (reg_read(AXP2101_REG_BAT_PCT, &pct, 1) == ESP_OK) {
        out->bat_percent = (pct > 100) ? 100 : pct;
    }

    uint8_t vbuf[2] = {0};
    if (out->bat_connected && reg_read(AXP2101_REG_VBAT_H, vbuf, 2) == ESP_OK) {
        out->bat_mv = (uint16_t)(((vbuf[0] & 0x1F) << 8) | vbuf[1]);
    }
    if (reg_read(AXP2101_REG_VBUS_H, vbuf, 2) == ESP_OK) {
        out->vbus_mv = (uint16_t)(((vbuf[0] & 0x3F) << 8) | vbuf[1]);
    }
    if (reg_read(AXP2101_REG_VSYS_H, vbuf, 2) == ESP_OK) {
        out->sys_mv = (uint16_t)(((vbuf[0] & 0x3F) << 8) | vbuf[1]);
    }

    return ESP_OK;
}

int nezu_pmu_poll_pwr_key(void)
{
    if (!s_pmu_dev) return 0;
    uint8_t st = 0;
    if (reg_read(AXP2101_REG_INTSTS2, &st, 1) != ESP_OK) return 0;
    uint8_t mask = st & (AXP2101_IRQ_PKEY_SHORT | AXP2101_IRQ_PKEY_LONG);
    if (!mask) return 0;
    /* Write 1s back to clear latched bits */
    reg_write(AXP2101_REG_INTSTS2, mask);
    if (mask & AXP2101_IRQ_PKEY_LONG)  return 2;
    if (mask & AXP2101_IRQ_PKEY_SHORT) return 1;
    return 0;
}

void nezu_pmu_power_off(void)
{
    if (!s_pmu_dev) return;
    uint8_t val = 0;
    if (reg_read(AXP2101_REG_COMM_CFG, &val, 1) == ESP_OK) {
        reg_write(AXP2101_REG_COMM_CFG, val | 0x01);
    }
}
