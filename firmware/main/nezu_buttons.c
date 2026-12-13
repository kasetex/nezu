#include "nezu_buttons.h"
#include "nezu_pmu.h"
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_log.h"

#define TAG "nezu_btn"

#define PIN_BTN_BOOT   GPIO_NUM_0
#define PIN_BTN_IO18   GPIO_NUM_18

#define POLL_MS        20
#define DEBOUNCE_MS    40
#define LONG_PRESS_MS  650
#define DOUBLE_WIN_MS  260

typedef struct {
    gpio_num_t pin;
    nezu_hw_btn_t id;
    bool stable_pressed;
    bool last_raw;
    int64_t raw_since_ms;
    int64_t pressed_at_ms;
    bool long_fired;
    int click_count;
    int64_t last_release_ms;
} gpio_btn_state_t;

static nezu_btn_cb_t s_cb = NULL;

static void update_gpio_btn(gpio_btn_state_t *b, int64_t now_ms)
{
    bool raw_pressed = (gpio_get_level(b->pin) == 0); /* Active LOW with pull-up */
    if (raw_pressed != b->last_raw) {
        b->last_raw = raw_pressed;
        b->raw_since_ms = now_ms;
    }

    if (raw_pressed != b->stable_pressed && (now_ms - b->raw_since_ms) >= DEBOUNCE_MS) {
        b->stable_pressed = raw_pressed;
        if (b->stable_pressed) {
            b->pressed_at_ms = now_ms;
            b->long_fired = false;
        } else {
            /* Released */
            if (!b->long_fired) {
                b->click_count++;
                b->last_release_ms = now_ms;
                if (b->click_count >= 2) {
                    b->click_count = 0;
                    if (s_cb) s_cb(b->id, NEZU_BTN_EVT_DOUBLE);
                }
            }
        }
    }

    /* Fire LONG immediately while still held */
    if (b->stable_pressed && !b->long_fired && (now_ms - b->pressed_at_ms) >= LONG_PRESS_MS) {
        b->long_fired = true;
        b->click_count = 0;
        if (s_cb) s_cb(b->id, NEZU_BTN_EVT_LONG);
    }

    /* Fire SINGLE SHORT once double-click window expires */
    if (!b->stable_pressed && b->click_count == 1 && (now_ms - b->last_release_ms) >= DOUBLE_WIN_MS) {
        b->click_count = 0;
        if (s_cb) s_cb(b->id, NEZU_BTN_EVT_SHORT);
    }
}

static void buttons_task(void *arg)
{
    (void)arg;
    gpio_btn_state_t btns[2] = {
        { .pin = PIN_BTN_BOOT, .id = NEZU_BTN_BOOT },
        { .pin = PIN_BTN_IO18, .id = NEZU_BTN_IO18 },
    };

    int pwr_div = 0;
    while (1) {
        int64_t now_ms = esp_timer_get_time() / 1000;
        update_gpio_btn(&btns[0], now_ms);
        update_gpio_btn(&btns[1], now_ms);

        /* Poll AXP2101 PWR key IRQ every ~60ms */
        if (++pwr_div >= 3) {
            pwr_div = 0;
            int pk = nezu_pmu_poll_pwr_key();
            if (pk == 1 && s_cb)      s_cb(NEZU_BTN_PWR, NEZU_BTN_EVT_SHORT);
            else if (pk == 2 && s_cb) s_cb(NEZU_BTN_PWR, NEZU_BTN_EVT_LONG);
        }

        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
}

void nezu_buttons_init(nezu_btn_cb_t cb)
{
    s_cb = cb;

    gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << PIN_BTN_BOOT) | (1ULL << PIN_BTN_IO18),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&cfg);

    xTaskCreatePinnedToCore(buttons_task, "nezu_btn", 3072, NULL, 4, NULL, 0);
    ESP_LOGI(TAG, "Physical buttons initialized (BOOT=GPIO0, PWR=AXP2101, IO18=GPIO18)");
}
