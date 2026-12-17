/* platform/esp32/ma_wifi_esp32.c - ESP-IDF Wi-Fi STA connection manager. */
#include "ma_wifi_esp32.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_log.h"
#include <stdio.h>
#include <string.h>

#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1
#define WIFI_MAX_RETRY     5

static const char *TAG = "ma_wifi";

static EventGroupHandle_t s_wifi_eg;
static esp_netif_t *s_sta_netif;
static bool s_initialized;
static bool s_started;
static bool s_connected;
static int s_retry_num;
static char s_ip_str[16];
static char s_ssid_str[33];

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    (void)arg;
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        s_connected = false;
        s_ip_str[0] = '\0';
        if (s_retry_num < WIFI_MAX_RETRY) {
            s_retry_num++;
            esp_wifi_connect();
        } else if (s_wifi_eg) {
            xEventGroupSetBits(s_wifi_eg, WIFI_FAIL_BIT);
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        snprintf(s_ip_str, sizeof(s_ip_str), IPSTR, IP2STR(&event->ip_info.ip));
        s_retry_num = 0;
        s_connected = true;
        if (s_wifi_eg) xEventGroupSetBits(s_wifi_eg, WIFI_CONNECTED_BIT);
    }
}

ma_status ma_wifi_esp32_init(void)
{
    esp_err_t err;
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();

    if (s_initialized) return MA_OK;

    err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_netif_init failed: %s", esp_err_to_name(err));
        return MA_ERR_NET;
    }

    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "esp_event_loop_create_default failed: %s",
                 esp_err_to_name(err));
        return MA_ERR_NET;
    }

    s_sta_netif = esp_netif_create_default_wifi_sta();
    if (!s_sta_netif) return MA_ERR_NOMEM;

    s_wifi_eg = xEventGroupCreate();
    if (!s_wifi_eg) return MA_ERR_NOMEM;

    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_init failed: %s", esp_err_to_name(err));
        return MA_ERR_NET;
    }

    if (esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                            &wifi_event_handler, NULL, NULL) != ESP_OK ||
        esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                            &wifi_event_handler, NULL, NULL) != ESP_OK) {
        return MA_ERR_NET;
    }

    if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK) return MA_ERR_NET;

    s_initialized = true;
    return MA_OK;
}

ma_status ma_wifi_esp32_connect(const char *ssid, const char *password,
                                uint32_t timeout_ms)
{
    wifi_config_t wifi_config;
    EventBits_t bits;
    TickType_t ticks;
    esp_err_t err;

    if (!ssid || !ssid[0]) return MA_ERR_INVAL;
    if (!s_initialized) {
        ma_status st = ma_wifi_esp32_init();
        if (st != MA_OK) return st;
    }

    memset(&wifi_config, 0, sizeof(wifi_config));
    snprintf((char *)wifi_config.sta.ssid, sizeof(wifi_config.sta.ssid),
             "%s", ssid);
    if (password && password[0]) {
        snprintf((char *)wifi_config.sta.password,
                 sizeof(wifi_config.sta.password), "%s", password);
        wifi_config.sta.threshold.authmode = WIFI_AUTH_WPA_WPA2_PSK;
    } else {
        wifi_config.sta.threshold.authmode = WIFI_AUTH_OPEN;
    }
    wifi_config.sta.pmf_cfg.capable = true;
    wifi_config.sta.pmf_cfg.required = false;

    snprintf(s_ssid_str, sizeof(s_ssid_str), "%s", ssid);
    s_connected = false;
    s_ip_str[0] = '\0';
    s_retry_num = 0;
    xEventGroupClearBits(s_wifi_eg, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT);

    if (s_started) {
        esp_wifi_disconnect();
        esp_wifi_stop();
        s_started = false;
    }

    err = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_set_config failed: %s", esp_err_to_name(err));
        return MA_ERR_NET;
    }

    err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_start failed: %s", esp_err_to_name(err));
        return MA_ERR_NET;
    }
    s_started = true;

    ticks = timeout_ms > 0 ? pdMS_TO_TICKS(timeout_ms) : pdMS_TO_TICKS(15000);
    bits = xEventGroupWaitBits(s_wifi_eg, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
                               pdFALSE, pdFALSE, ticks);
    if (bits & WIFI_CONNECTED_BIT) return MA_OK;
    return MA_ERR_NET;
}

void ma_wifi_esp32_get_info(ma_wifi_esp32_info *out)
{
    wifi_ap_record_t ap;
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->connected = s_connected;
    snprintf(out->ssid, sizeof(out->ssid), "%s", s_ssid_str);
    snprintf(out->ip, sizeof(out->ip), "%s", s_ip_str);
    if (s_connected && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        out->rssi = ap.rssi;
        if (!out->ssid[0]) {
            snprintf(out->ssid, sizeof(out->ssid), "%s", (const char *)ap.ssid);
        }
    }
}
