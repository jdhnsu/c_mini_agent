/* platform/esp32/ma_tools_esp32.c - safe read-only ESP32 device tools. */
#include "ma_tools_esp32.h"
#include "ma_wifi_esp32.h"
#include "sdkconfig.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_system.h"
#include "esp_timer.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static const char *reset_reason_str(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:  return "power_on";
    case ESP_RST_EXT:      return "external_pin";
    case ESP_RST_SW:       return "software";
    case ESP_RST_PANIC:    return "panic";
    case ESP_RST_INT_WDT:  return "int_wdt";
    case ESP_RST_TASK_WDT: return "task_wdt";
    case ESP_RST_WDT:      return "other_wdt";
    case ESP_RST_DEEPSLEEP:return "deep_sleep";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_SDIO:     return "sdio";
    default:               return "unknown";
    }
}

static ma_status tool_get_device_info(void *user, const uint8_t *args,
                                      uint32_t args_len, ma_tool_io *io)
{
    esp_chip_info_t chip;
    ma_wifi_esp32_info wifi;
    uint32_t free_heap, min_heap, free_psram;
    int n;

    (void)user;
    (void)args;
    (void)args_len;
    if (!io || !io->out || io->out_cap == 0) return MA_ERR_INVAL;

    esp_chip_info(&chip);
    ma_wifi_esp32_get_info(&wifi);
    free_heap = (uint32_t)esp_get_free_heap_size();
    min_heap = (uint32_t)esp_get_minimum_free_heap_size();
    free_psram = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);

    n = snprintf((char *)io->out, io->out_cap,
                 "{\"target\":\"%s\",\"cores\":%u,\"revision\":%u,"
                 "\"idf\":\"%s\",\"free_heap\":%" PRIu32 ","
                 "\"min_free_heap\":%" PRIu32 ",\"free_psram\":%" PRIu32 ","
                 "\"wifi_connected\":%s,\"ssid\":\"%s\",\"ip\":\"%s\","
                 "\"rssi\":%d}",
                 CONFIG_IDF_TARGET, (unsigned)chip.cores,
                 (unsigned)chip.revision, esp_get_idf_version(),
                 free_heap, min_heap, free_psram,
                 wifi.connected ? "true" : "false",
                 wifi.ssid, wifi.ip, wifi.rssi);
    if (n < 0) return MA_ERR_TOOL;
    if ((uint32_t)n >= io->out_cap) {
        io->out_len = io->out_cap - 1;
        io->truncated = 1;
    } else {
        io->out_len = (uint32_t)n;
    }
    io->exit_code = 0;
    return MA_OK;
}

static ma_status tool_get_uptime(void *user, const uint8_t *args,
                                 uint32_t args_len, ma_tool_io *io)
{
    int64_t us = esp_timer_get_time();
    uint64_t ms = us > 0 ? (uint64_t)(us / 1000) : 0;
    const char *reason = reset_reason_str(esp_reset_reason());
    int n;

    (void)user;
    (void)args;
    (void)args_len;
    if (!io || !io->out || io->out_cap == 0) return MA_ERR_INVAL;

    n = snprintf((char *)io->out, io->out_cap,
                 "{\"uptime_ms\":%" PRIu64 ",\"uptime_s\":%" PRIu64 ","
                 "\"reset_reason\":\"%s\"}",
                 ms, ms / 1000ULL, reason);
    if (n < 0) return MA_ERR_TOOL;
    if ((uint32_t)n >= io->out_cap) {
        io->out_len = io->out_cap - 1;
        io->truncated = 1;
    } else {
        io->out_len = (uint32_t)n;
    }
    io->exit_code = 0;
    return MA_OK;
}

static const ma_tool_def s_esp32_tools[] = {
    {
        "get_device_info",
        "Get ESP32 target chip, IDF version, free heap/PSRAM, and Wi-Fi status.",
        "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}",
        tool_get_device_info,
        NULL,
        NULL,
        NULL,
        NULL
    },
    {
        "get_uptime",
        "Get ESP32 uptime in milliseconds/seconds and last reset reason.",
        "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}",
        tool_get_uptime,
        NULL,
        NULL,
        NULL,
        NULL
    }
};

const ma_tool_def *ma_tools_esp32_defs(uint32_t *count)
{
    if (count) *count = (uint32_t)(sizeof(s_esp32_tools) / sizeof(s_esp32_tools[0]));
    return s_esp32_tools;
}
