/* platform/esp32/ma_http_esp32.c - ESP-IDF streaming HTTPS adapter. */
#include "ma_http_esp32.h"
#include "sdkconfig.h"
#include "esp_http_client.h"
#include "esp_err.h"
#if CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
#include "esp_crt_bundle.h"
#endif
#include <stdio.h>
#include <string.h>

#define MA_ESP32_TX_CHUNK 512
#define MA_ESP32_RX_BUF   2048
#define MA_ESP32_TX_HDR   1024

typedef struct {
    ma_agent *agent;
    ma_http_esp32_event_cb on_event;
    void *event_user;
    ma_http_esp32_result *result;
    ma_status status;
    int http_code;
    int abort_response;
} ma_http_esp32_ctx;

static void set_message(ma_http_esp32_result *result, const char *message)
{
    if (!result) return;
    snprintf(result->message, sizeof(result->message), "%s",
             message ? message : "");
}

static int drain_events(ma_http_esp32_ctx *ctx)
{
    ma_event event;
    while (ma_agent_poll_event(ctx->agent, &event)) {
        if (ctx->on_event &&
            ctx->on_event(ctx->event_user, &event) != 0) {
            ctx->abort_response = 1;
            ctx->status = MA_ERR_NET;
            set_message(ctx->result, "event callback aborted request");
            return 0;
        }
    }
    return 1;
}

static esp_err_t http_event_cb(esp_http_client_event_t *evt)
{
    ma_http_esp32_ctx *ctx = (ma_http_esp32_ctx *)evt->user_data;
    const uint8_t *src;
    uint32_t off = 0, len;

    if (!ctx) return ESP_OK;

    if (evt->event_id == HTTP_EVENT_ON_STATUS_CODE) {
        ctx->http_code = esp_http_client_get_status_code(evt->client);
        if (ctx->result) ctx->result->http_code = ctx->http_code;
        return ESP_OK;
    }

    if (evt->event_id != HTTP_EVENT_ON_DATA || !evt->data || evt->data_len <= 0)
        return ESP_OK;

    if (ctx->http_code == 0) {
        ctx->http_code = esp_http_client_get_status_code(evt->client);
        if (ctx->result) ctx->result->http_code = ctx->http_code;
    }

    if (!drain_events(ctx)) return ESP_FAIL;

    len = (uint32_t)evt->data_len;
    src = (const uint8_t *)evt->data;

    if (ctx->http_code >= 400) {
        if (ctx->result) {
            uint32_t used = (uint32_t)strlen(ctx->result->message);
            uint32_t avail = (uint32_t)(sizeof(ctx->result->message) - 1 - used);
            uint32_t n = len < avail ? len : avail;
            if (n > 0) {
                memcpy(ctx->result->message + used, src, n);
                ctx->result->message[used + n] = '\0';
            }
        }
        return ESP_OK;
    }

    while (off < len) {
        uint32_t got = ma_agent_feed_response(ctx->agent, src + off, len - off);
        if (!drain_events(ctx)) return ESP_FAIL;
        if (got > 0) {
            off += got;
            continue;
        }
        if (ma_agent_get_state(ctx->agent) == MA_STATE_IDLE ||
            ma_agent_get_state(ctx->agent) == MA_STATE_EXEC_TOOLS) {
            return ESP_OK;
        }
        if (ma_agent_get_state(ctx->agent) == MA_STATE_ERROR) {
            ctx->status = ma_agent_get_error(ctx->agent);
            set_message(ctx->result, ma_status_str(ctx->status));
            return ESP_FAIL;
        }
    }
    return ESP_OK;
}

static int header_prefix_eq(const char *line, const char *name)
{
    size_t n = strlen(name);
    size_t i;
    for (i = 0; i < n; i++) {
        unsigned char a = (unsigned char)line[i];
        unsigned char b = (unsigned char)name[i];
        if (a >= 'A' && a <= 'Z') a = (unsigned char)(a + ('a' - 'A'));
        if (a != b) return 0;
    }
    return line[n] == ':';
}

static ma_status set_extra_header(esp_http_client_handle_t http,
                                  const char *line)
{
    const char *colon = strchr(line, ':');
    char name[MA_CFG_HDR_MAX];
    size_t nlen;
    const char *val;

    if (!colon || colon == line) return MA_ERR_INVAL;
    nlen = (size_t)(colon - line);
    if (nlen >= sizeof(name)) nlen = sizeof(name) - 1;
    memcpy(name, line, nlen);
    name[nlen] = '\0';
    val = colon + 1;
    while (*val == ' ' || *val == '\t') val++;
    return esp_http_client_set_header(http, name, val) == ESP_OK
               ? MA_OK
               : MA_ERR_NET;
}

static ma_status pull_request_chunk(ma_http_esp32_ctx *ctx, uint8_t *dst,
                                    uint32_t cap, uint32_t *out_len)
{
    *out_len = 0;
    for (;;) {
        uint32_t n;
        ma_status st;
        if (!drain_events(ctx)) return MA_ERR_NET;
        n = ma_agent_read_request(ctx->agent, dst, cap);
        if (n > 0) {
            *out_len = n;
            return MA_OK;
        }
        if (ma_agent_get_state(ctx->agent) != MA_STATE_BUILD_REQ)
            return MA_OK;
        st = ma_agent_step(ctx->agent);
        if (st == MA_OK || st == MA_AGAIN) continue;
        ctx->status = st;
        set_message(ctx->result, ma_status_str(st));
        return st;
    }
}

static ma_status configure_headers(esp_http_client_handle_t http,
                                   const ma_profile *profile)
{
    char auth_val[MA_CFG_KEY_MAX + 32];
    int have_anthropic_version = 0;
    uint32_t i;

    esp_http_client_delete_all_headers(http);
    if (esp_http_client_set_header(http, "Content-Type", "application/json") != ESP_OK ||
        esp_http_client_set_header(http, "Accept", "text/event-stream") != ESP_OK ||
        esp_http_client_set_header(http, "User-Agent", "c-mini-agent/1") != ESP_OK) {
        return MA_ERR_NET;
    }

    if (profile->api_key[0] && profile->auth_header[0] && !profile->auth_query) {
        int n = snprintf(auth_val, sizeof(auth_val), "%s%s",
                         profile->auth_prefix, profile->api_key);
        if (n < 0 || (size_t)n >= sizeof(auth_val)) return MA_ERR_OVERFLOW;
        if (esp_http_client_set_header(http, profile->auth_header, auth_val) != ESP_OK)
            return MA_ERR_NET;
    }

    for (i = 0; i < profile->extra_header_count; i++) {
        ma_status st;
        if (header_prefix_eq(profile->extra_headers[i], "anthropic-version"))
            have_anthropic_version = 1;
        st = set_extra_header(http, profile->extra_headers[i]);
        if (st != MA_OK) return st;
    }
    if (profile->protocol == MA_PROTO_ANTHROPIC && !have_anthropic_version) {
        if (esp_http_client_set_header(http, "anthropic-version", "2023-06-01") != ESP_OK)
            return MA_ERR_NET;
    }
    return MA_OK;
}

static ma_status perform_one(ma_http_esp32 *client, ma_agent *agent,
                             const ma_profile *profile,
                             ma_http_esp32_event_cb on_event, void *event_user,
                             ma_http_esp32_result *result)
{
    ma_http_esp32_ctx ctx;
    char url[MA_CFG_URL_BUILT_MAX];
    esp_http_client_handle_t http = (esp_http_client_handle_t)client->client;
    uint8_t chunk_a[MA_ESP32_TX_CHUNK];
    uint8_t chunk_b[MA_ESP32_TX_CHUNK];
    uint8_t *cur = chunk_a;
    uint8_t *next = chunk_b;
    uint32_t cur_len = 0, next_len = 0;
    esp_err_t err;
    ma_status st;
    int timeout_ms = profile->timeout_ms > 0 ? profile->timeout_ms : 60000;

    memset(&ctx, 0, sizeof(ctx));
    ctx.agent = agent;
    ctx.on_event = on_event;
    ctx.event_user = event_user;
    ctx.result = result;
    ctx.status = MA_OK;

    st = ma_profile_endpoint(profile, url, sizeof(url));
    if (st != MA_OK) return st;

    if (!http || strcmp(client->last_url, url) != 0) {
        esp_http_client_config_t cfg;
        if (http) {
            esp_http_client_cleanup(http);
            client->client = NULL;
            http = NULL;
        }
        memset(&cfg, 0, sizeof(cfg));
        cfg.url = url;
        cfg.method = HTTP_METHOD_POST;
        cfg.timeout_ms = timeout_ms;
        cfg.buffer_size = MA_ESP32_RX_BUF;
        cfg.buffer_size_tx = MA_ESP32_TX_HDR;
        cfg.event_handler = http_event_cb;
        cfg.user_data = &ctx;
        cfg.disable_auto_redirect = true;
        cfg.keep_alive_enable = true;
#if CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
        cfg.crt_bundle_attach = esp_crt_bundle_attach;
#endif
        http = esp_http_client_init(&cfg);
        if (!http) {
            set_message(result, "esp_http_client_init failed");
            return MA_ERR_NOMEM;
        }
        client->client = http;
        snprintf(client->last_url, sizeof(client->last_url), "%s", url);
    } else {
        esp_http_client_set_method(http, HTTP_METHOD_POST);
        esp_http_client_set_timeout_ms(http, timeout_ms);
        esp_http_client_set_user_data(http, &ctx);
        esp_http_client_clear_response_buffer(http);
    }

    st = configure_headers(http, profile);
    if (st != MA_OK) return st;

    st = pull_request_chunk(&ctx, cur, MA_ESP32_TX_CHUNK, &cur_len);
    if (st != MA_OK) return st;

    err = esp_http_client_open(http, cur_len > 0 ? -1 : 0);
    if (err != ESP_OK) {
        /* Retry once in case a keep-alive socket was closed remotely. */
        esp_http_client_close(http);
        err = esp_http_client_open(http, cur_len > 0 ? -1 : 0);
    }
    if (err != ESP_OK) {
        if (result) {
            result->esp_err = (int)err;
            esp_http_client_get_and_clear_last_tls_error(
                http, &result->tls_err, &result->tls_flags);
            snprintf(result->message, sizeof(result->message),
                     "connect failed: %s", esp_err_to_name(err));
        }
        esp_http_client_close(http);
        return MA_ERR_NET;
    }

    while (cur_len > 0) {
        uint8_t *tmp;
        bool last_chunk;
        int wlen;

        st = pull_request_chunk(&ctx, next, MA_ESP32_TX_CHUNK, &next_len);
        if (st != MA_OK) {
            esp_http_client_close(http);
            return st;
        }
        last_chunk = (next_len == 0);
        if (esp_http_client_chunk_write_begin(http, (int)cur_len) != 0) {
            if (result) set_message(result, "chunk write begin failed");
            esp_http_client_close(http);
            return MA_ERR_NET;
        }
        wlen = esp_http_client_write(http, (const char *)cur, (int)cur_len);
        if (wlen != (int)cur_len ||
            esp_http_client_chunk_write_end(http, last_chunk) != 0) {
            if (result) set_message(result, "chunk write failed");
            esp_http_client_close(http);
            return MA_ERR_NET;
        }
        tmp = cur;
        cur = next;
        next = tmp;
        cur_len = next_len;
    }

    err = esp_http_client_perform(http);
    if (result) {
        result->esp_err = (int)err;
        if (ctx.http_code > 0) result->http_code = ctx.http_code;
        else result->http_code = esp_http_client_get_status_code(http);
        esp_http_client_get_and_clear_last_tls_error(
            http, &result->tls_err, &result->tls_flags);
    }

    if (ctx.status != MA_OK) {
        esp_http_client_close(http);
        return ctx.status;
    }
    if (result && result->http_code >= 400) {
        esp_http_client_close(http);
        return MA_ERR_HTTP;
    }
    if (err != ESP_OK) {
        if (result && !result->message[0]) {
            snprintf(result->message, sizeof(result->message),
                     "http perform failed: %s", esp_err_to_name(err));
        }
        esp_http_client_close(http);
        return MA_ERR_NET;
    }

    if (ma_agent_get_state(agent) == MA_STATE_AWAIT_RESP) {
        set_message(result, "provider stream ended before a completion sentinel");
        esp_http_client_close(http);
        return MA_ERR_PROTO;
    }

    if (!drain_events(&ctx)) {
        esp_http_client_close(http);
        return MA_ERR_NET;
    }
    return MA_OK;
}

ma_status ma_http_esp32_init(ma_http_esp32 *client)
{
    if (!client) return MA_ERR_INVAL;
    memset(client, 0, sizeof(*client));
    return MA_OK;
}

void ma_http_esp32_close(ma_http_esp32 *client)
{
    if (!client) return;
    if (client->client) {
        esp_http_client_cleanup((esp_http_client_handle_t)client->client);
        client->client = NULL;
    }
    memset(client, 0, sizeof(*client));
}

ma_status ma_http_esp32_run(ma_http_esp32 *client, ma_agent *agent,
                            const ma_profile *profile,
                            ma_http_esp32_event_cb on_event, void *event_user,
                            ma_http_esp32_result *result)
{
    ma_http_esp32_result local;
    ma_status st;

    if (!client || !agent || !profile) return MA_ERR_INVAL;
    if (!result) result = &local;
    memset(result, 0, sizeof(*result));

    for (;;) {
        ma_state state = ma_agent_get_state(agent);
        if (state == MA_STATE_ERROR) {
            ma_http_esp32_close(client);
            return ma_agent_get_error(agent);
        }
        if (state == MA_STATE_IDLE) {
            ma_http_esp32_close(client);
            return MA_OK;
        }
        if (state == MA_STATE_EXEC_TOOLS) {
            st = ma_agent_step(agent);
            if (st == MA_OK || st == MA_AGAIN) {
                ma_http_esp32_ctx ctx;
                memset(&ctx, 0, sizeof(ctx));
                ctx.agent = agent;
                ctx.on_event = on_event;
                ctx.event_user = event_user;
                ctx.result = result;
                if (!drain_events(&ctx)) {
                    ma_http_esp32_close(client);
                    return MA_ERR_NET;
                }
                continue;
            }
            ma_http_esp32_close(client);
            return st;
        }
        if (state != MA_STATE_BUILD_REQ) {
            ma_http_esp32_close(client);
            return MA_ERR_STATE;
        }

        result->http_code = 0;
        result->esp_err = 0;
        result->tls_err = 0;
        result->tls_flags = 0;
        result->message[0] = '\0';
        result->requests++;
        st = perform_one(client, agent, profile, on_event, event_user, result);
        if (st != MA_OK) {
            ma_http_esp32_close(client);
            return st;
        }
    }
}
