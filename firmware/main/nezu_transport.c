#include "nezu_transport.h"
#include <string.h>
#include <errno.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/usb_serial_jtag.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "lwip/sockets.h"
#include "lwip/netdb.h"

#define TAG "nezu_link"
#define LINK_TIMEOUT_MS 8000

static SemaphoreHandle_t s_tx_mutex = NULL;
static nezu_frame_cb_t s_user_cb = NULL;
static uint8_t s_tx_seq = 0;
static uint8_t *s_tx_buf = NULL; /* Allocated in PSRAM to save internal DMA SRAM */

static volatile int64_t s_last_usb_rx_ms = 0;
static volatile int64_t s_last_wifi_rx_ms = 0;
static volatile int s_tcp_sock = -1;
static volatile bool s_wifi_enabled = false;
static volatile bool s_wifi_connected = false;
static bool s_wifi_inited = false;

static char s_wifi_ssid[33] = {0};
static char s_wifi_pass[65] = {0};
static char s_host_ip[48] = {0};
static uint16_t s_host_port = 7842;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void on_usb_frame(uint8_t msg_type, uint8_t seq, const uint8_t *payload, uint16_t len)
{
    s_last_usb_rx_ms = now_ms();
    if (s_user_cb) s_user_cb(msg_type, seq, payload, len);
}

static void on_wifi_frame(uint8_t msg_type, uint8_t seq, const uint8_t *payload, uint16_t len)
{
    s_last_wifi_rx_ms = now_ms();
    if (s_user_cb) s_user_cb(msg_type, seq, payload, len);
}

static void usb_rx_task(void *arg)
{
    (void)arg;
    nezu_parser_t *parser = (nezu_parser_t *)heap_caps_calloc(1, sizeof(nezu_parser_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *rx = (uint8_t *)heap_caps_malloc(512, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!parser || !rx) vTaskDelete(NULL);
    nezu_parser_init(parser, on_usb_frame);

    while (1) {
        int n = usb_serial_jtag_read_bytes(rx, 512, pdMS_TO_TICKS(20));
        if (n > 0) {
            nezu_parser_feed(parser, rx, (size_t)n);
        }
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (s_wifi_enabled && s_wifi_ssid[0] != '\0') {
            esp_wifi_connect();
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_wifi_connected = false;
        if (s_wifi_enabled && s_wifi_ssid[0] != '\0') {
            esp_wifi_connect();
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_wifi_connected = true;
        ESP_LOGI(TAG, "Wi-Fi STA connected");
    }
}

static void load_wifi_nvs(void)
{
    nvs_handle_t h;
    if (nvs_open("nezu", NVS_READONLY, &h) != ESP_OK) return;
    size_t len = sizeof(s_wifi_ssid);
    nvs_get_str(h, "wifi_ssid", s_wifi_ssid, &len);
    len = sizeof(s_wifi_pass);
    nvs_get_str(h, "wifi_pass", s_wifi_pass, &len);
    len = sizeof(s_host_ip);
    nvs_get_str(h, "host_ip", s_host_ip, &len);
    uint16_t port = 0;
    if (nvs_get_u16(h, "host_port", &port) == ESP_OK && port > 0) {
        s_host_port = port;
    }
    uint8_t en = 0;
    if (nvs_get_u8(h, "wifi_en", &en) == ESP_OK) {
        s_wifi_enabled = (en != 0);
    }
    nvs_close(h);
}

static void wifi_start_if_needed(void)
{
    if (s_wifi_inited || s_wifi_ssid[0] == '\0') return;
    ESP_ERROR_CHECK(esp_netif_init());
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_ERROR_CHECK(err);
    }
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));

    wifi_config_t wcfg = {0};
    strncpy((char *)wcfg.sta.ssid, s_wifi_ssid, sizeof(wcfg.sta.ssid) - 1);
    strncpy((char *)wcfg.sta.password, s_wifi_pass, sizeof(wcfg.sta.password) - 1);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wcfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    s_wifi_inited = true;
}

static void wifi_tcp_task(void *arg)
{
    (void)arg;
    nezu_parser_t *parser = (nezu_parser_t *)heap_caps_calloc(1, sizeof(nezu_parser_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *rx = (uint8_t *)heap_caps_malloc(512, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!parser || !rx) vTaskDelete(NULL);
    nezu_parser_init(parser, on_wifi_frame);

    while (1) {
        if (!s_wifi_enabled || !s_wifi_connected || s_host_ip[0] == '\0') {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        int sock = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
        if (sock < 0) {
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }

        struct sockaddr_in dest = {0};
        dest.sin_family = AF_INET;
        dest.sin_port = htons(s_host_port);
        inet_pton(AF_INET, s_host_ip, &dest.sin_addr);

        struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        int one = 1;
        setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

        if (connect(sock, (struct sockaddr *)&dest, sizeof(dest)) != 0) {
            close(sock);
            vTaskDelay(pdMS_TO_TICKS(3000));
            continue;
        }

        s_tcp_sock = sock;
        ESP_LOGI(TAG, "TCP linked to %s:%u", s_host_ip, s_host_port);

        while (s_wifi_enabled && s_wifi_connected) {
            int n = recv(sock, rx, 512, 0);
            if (n > 0) {
                nezu_parser_feed(parser, rx, (size_t)n);
            } else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
                break;
            }
        }

        s_tcp_sock = -1;
        close(sock);
        vTaskDelay(pdMS_TO_TICKS(1500));
    }
}

esp_err_t nezu_transport_init(nezu_frame_cb_t on_frame)
{
    s_user_cb = on_frame;
    s_tx_mutex = xSemaphoreCreateMutex();
    if (!s_tx_mutex) return ESP_ERR_NO_MEM;

    s_tx_buf = (uint8_t *)heap_caps_malloc(NEZU_MAX_PAYLOAD + NEZU_FRAME_OVERHEAD, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_tx_buf) return ESP_ERR_NO_MEM;

    usb_serial_jtag_driver_config_t usb_cfg = {
        .rx_buffer_size = 2048,
        .tx_buffer_size = 2048,
    };
    esp_err_t err = usb_serial_jtag_driver_install(&usb_cfg);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "USB-Serial/JTAG install failed: %s", esp_err_to_name(err));
        return err;
    }

    load_wifi_nvs();
    if (s_wifi_enabled && s_wifi_ssid[0] != '\0') {
        wifi_start_if_needed();
    }

    xTaskCreatePinnedToCore(usb_rx_task, "nezu_usb_rx", 6144, NULL, 5, NULL, 0);
    xTaskCreatePinnedToCore(wifi_tcp_task, "nezu_tcp_rx", 6144, NULL, 4, NULL, 0);
    return ESP_OK;
}

esp_err_t nezu_transport_send(uint8_t msg_type, const uint8_t *payload, uint16_t len)
{
    if (!s_tx_mutex) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(s_tx_mutex, pdMS_TO_TICKS(50)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    size_t frame_len = nezu_encode_frame(s_tx_buf, NEZU_MAX_PAYLOAD + NEZU_FRAME_OVERHEAD,
                                         msg_type, s_tx_seq++, payload, len);
    esp_err_t ret = ESP_FAIL;

    if (frame_len > 0) {
        /* Always write to USB-Serial/JTAG when connected (non-blocking short timeout) */
        int written = usb_serial_jtag_write_bytes((const char *)s_tx_buf, frame_len, pdMS_TO_TICKS(10));
        if (written > 0) ret = ESP_OK;

        /* Also mirror to Wi-Fi TCP socket if connected */
        int sock = s_tcp_sock;
        if (sock >= 0) {
            if (send(sock, s_tx_buf, frame_len, 0) > 0) {
                ret = ESP_OK;
            }
        }
    }

    xSemaphoreGive(s_tx_mutex);
    return ret;
}

esp_err_t nezu_transport_send_json(uint8_t msg_type, const char *json_str)
{
    if (!json_str) return ESP_ERR_INVALID_ARG;
    size_t len = strlen(json_str);
    if (len > NEZU_MAX_PAYLOAD) len = NEZU_MAX_PAYLOAD;
    return nezu_transport_send(msg_type, (const uint8_t *)json_str, (uint16_t)len);
}

nezu_link_mode_t nezu_transport_link_mode(void)
{
    int64_t t = now_ms();
    if (s_last_usb_rx_ms > 0 && (t - s_last_usb_rx_ms) < LINK_TIMEOUT_MS) {
        return NEZU_LINK_USB;
    }
    if (s_last_wifi_rx_ms > 0 && (t - s_last_wifi_rx_ms) < LINK_TIMEOUT_MS) {
        return NEZU_LINK_WIFI;
    }
    return NEZU_LINK_OFFLINE;
}

void nezu_transport_set_wifi_enabled(bool enable)
{
    s_wifi_enabled = enable;
    if (enable && s_wifi_ssid[0] != '\0') {
        wifi_start_if_needed();
        esp_wifi_connect();
    } else if (!enable && s_wifi_inited) {
        esp_wifi_disconnect();
    }
}

bool nezu_transport_is_wifi_enabled(void)
{
    return s_wifi_enabled;
}
