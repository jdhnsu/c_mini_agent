/*
 * ma_http_linux.h - Linux HTTPS host adapter backed by libcurl.
 *
 * This file and src/platform/linux/ma_http_linux.c are host-only. The core remains
 * OS-independent and does not link libcurl. The adapter streams the request
 * FIFO and provider SSE callbacks without materializing either body.
 */
#ifndef MA_HTTP_LINUX_H
#define MA_HTTP_LINUX_H

#include "mini_agent.h"
#include "ma_config.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef int (*ma_http_event_cb)(void *user, const ma_event *event);

typedef struct {
    void *handle;                  /* CURL* (legacy sync use) */
    void *internal;                /* async request state */
} ma_http_linux;

typedef struct {
    uint32_t requests;
    long http_code;
    int transport_code;            /* libcurl CURLcode */
    char message[256];
} ma_http_result;

ma_status ma_http_linux_init(ma_http_linux *client);
void ma_http_linux_close(ma_http_linux *client);

/*
 * Run all requests in one ReAct turn, including tool rounds. The agent must
 * already be in BUILD_REQ (normally after ma_agent_user). on_event may be NULL;
 * callbacks are drained even when it is NULL to provide parser backpressure.
 */
ma_status ma_http_linux_run(ma_http_linux *client, ma_agent *agent,
                            const ma_profile *profile,
                            ma_http_event_cb on_event, void *event_user,
                            ma_http_result *result);

/* Non-blocking counterpart used by TUI event loops. start initializes the
 * current agent turn; poll performs bounded libcurl work and emits events.
 * MA_AGAIN means the request is still active. */
ma_status ma_http_linux_start(ma_http_linux *client, ma_agent *agent,
                              const ma_profile *profile,
                              ma_http_event_cb on_event, void *event_user,
                              ma_http_result *result);
ma_status ma_http_linux_poll(ma_http_linux *client, uint32_t timeout_ms);
void ma_http_linux_cancel(ma_http_linux *client);
bool ma_http_linux_active(const ma_http_linux *client);

#ifdef __cplusplus
}
#endif
#endif
