/*
 * ma_http_esp32.h - ESP-IDF HTTPS host adapter backed by esp_http_client.
 *
 * Streams request bodies via Transfer-Encoding: chunked from ma_agent's FIFO
 * and feeds SSE response chunks directly into ma_agent_feed_response().
 */
#ifndef MA_HTTP_ESP32_H
#define MA_HTTP_ESP32_H

#include "mini_agent.h"
#include "ma_config.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef int (*ma_http_esp32_event_cb)(void *user, const ma_event *event);

typedef struct {
    void *client;                  /* esp_http_client_handle_t (active turn) */
    char  last_url[MA_CFG_URL_BUILT_MAX];
} ma_http_esp32;

typedef struct {
    uint32_t requests;
    int      http_code;
    int      esp_err;              /* esp_err_t from esp_http_client */
    int      tls_err;              /* mbedtls error if any */
    int      tls_flags;            /* cert verify flags if any */
    char     message[256];
} ma_http_esp32_result;

ma_status ma_http_esp32_init(ma_http_esp32 *client);
void      ma_http_esp32_close(ma_http_esp32 *client);

/*
 * Run all requests in one ReAct turn, including local tool execution rounds.
 * The agent must already be in MA_STATE_BUILD_REQ (after ma_agent_user()).
 */
ma_status ma_http_esp32_run(ma_http_esp32 *client, ma_agent *agent,
                            const ma_profile *profile,
                            ma_http_esp32_event_cb on_event, void *event_user,
                            ma_http_esp32_result *result);

#ifdef __cplusplus
}
#endif
#endif
