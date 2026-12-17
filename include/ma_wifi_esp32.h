/*
 * ma_wifi_esp32.h - ESP-IDF Wi-Fi STA helper for c_mini_agent.
 */
#ifndef MA_WIFI_ESP32_H
#define MA_WIFI_ESP32_H

#include "ma_common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool connected;
    char ssid[33];
    char ip[16];
    int  rssi;
} ma_wifi_esp32_info;

/* Initialize netif, default event loop, and Wi-Fi STA driver once. */
ma_status ma_wifi_esp32_init(void);

/* Connect (or reconnect) to an AP and wait up to timeout_ms for an IP. */
ma_status ma_wifi_esp32_connect(const char *ssid, const char *password,
                                uint32_t timeout_ms);

/* Query current link state, IPv4 address, and RSSI. */
void ma_wifi_esp32_get_info(ma_wifi_esp32_info *out);

#ifdef __cplusplus
}
#endif
#endif
