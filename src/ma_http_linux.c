/* ma_http_linux.c - streaming Linux HTTPS adapter (libcurl host layer). */
#include "ma_http_linux.h"
#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    ma_agent *agent;
    ma_http_event_cb on_event;
    void *event_user;
    ma_http_result *result;
    ma_status status;
    int abort_response;
} ma_http_ctx;

static void set_message(ma_http_result *result, const char *message)
{
    if (!result) return;
    snprintf(result->message, sizeof(result->message), "%s",
             message ? message : "");
}

static int drain_events(ma_http_ctx *ctx)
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

static size_t upload_cb(char *dst, size_t size, size_t nmemb, void *user)
{
    ma_http_ctx *ctx = (ma_http_ctx *)user;
    size_t cap = size * nmemb;
    uint32_t n;
    ma_status st;
    if (!cap) return 0;

    for (;;) {
        if (!drain_events(ctx)) return CURL_READFUNC_ABORT;
        n = ma_agent_read_request(ctx->agent, (uint8_t *)dst,
                                  cap > UINT32_MAX ? UINT32_MAX : (uint32_t)cap);
        if (n) return (size_t)n;
        if (ma_agent_get_state(ctx->agent) != MA_STATE_BUILD_REQ)
            return 0;
        st = ma_agent_step(ctx->agent);
        if (st == MA_OK) continue;
        if (st == MA_AGAIN) continue;
        ctx->status = st;
        return CURL_READFUNC_ABORT;
    }
}

static size_t response_cb(const char *src, size_t size, size_t nmemb, void *user)
{
    ma_http_ctx *ctx = (ma_http_ctx *)user;
    size_t total = size * nmemb;
    uint32_t off = 0;
    uint32_t len = total > UINT32_MAX ? UINT32_MAX : (uint32_t)total;

    if (!drain_events(ctx)) return 0;
    if (ctx->result && ctx->result->http_code >= 400) {
        uint32_t n = len;
        uint32_t used = (uint32_t)strlen(ctx->result->message);
        if (n > sizeof(ctx->result->message) - 1 - used)
            n = (uint32_t)sizeof(ctx->result->message) - 1 - used;
        if (n) {
            memcpy(ctx->result->message + used, src, n);
            ctx->result->message[used + n] = '\0';
        }
        return total;
    }

    while (off < len) {
        uint32_t got = ma_agent_feed_response(ctx->agent,
                                              (const uint8_t *)src + off,
                                              len - off);
        if (!drain_events(ctx)) return 0;
        if (got) {
            off += got;
            continue;
        }
        if (ma_agent_get_state(ctx->agent) == MA_STATE_IDLE ||
            ma_agent_get_state(ctx->agent) == MA_STATE_EXEC_TOOLS) {
            return total;                 /* ignore bytes after stream sentinel */
        }
        if (ma_agent_get_state(ctx->agent) == MA_STATE_ERROR) {
            ctx->status = ma_agent_get_error(ctx->agent);
            set_message(ctx->result, ma_status_str(ctx->status));
            return 0;
        }
        /* The only non-error zero-consume case is event-ring backpressure.
         * Events were drained above, so retry the same parser byte range. */
        continue;
    }
    return total;
}

static size_t header_cb(const char *src, size_t size, size_t nmemb, void *user)
{
    ma_http_ctx *ctx = (ma_http_ctx *)user;
    size_t n = size * nmemb;
    if (n >= 7 && memcmp(src, "HTTP/", 5) == 0 && ctx->result) {
        const char *p = src + 5;
        while (p < src + n && *p != ' ' && *p != '\t') p++;
        while (p < src + n && (*p == ' ' || *p == '\t')) p++;
        if (p < src + n) ctx->result->http_code = strtol(p, NULL, 10);
    }
    return n;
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

static struct curl_slist *add_header(struct curl_slist *list, const char *line)
{
    return curl_slist_append(list, line);
}

static ma_status perform_one(CURL *curl, ma_agent *agent,
                             const ma_profile *profile,
                             ma_http_event_cb on_event, void *event_user,
                             ma_http_result *result)
{
    ma_http_ctx ctx;
    struct curl_slist *headers = NULL;
    char url[MA_CFG_URL_BUILT_MAX];
    char auth[MA_CFG_HDR_LINE_MAX * 2];
    char error[CURL_ERROR_SIZE];
    CURLcode code;
    ma_status st;
    uint32_t i;
    int have_anthropic_version = 0;

    memset(&ctx, 0, sizeof(ctx));
    ctx.agent = agent;
    ctx.on_event = on_event;
    ctx.event_user = event_user;
    ctx.result = result;
    ctx.status = MA_OK;
    memset(error, 0, sizeof(error));

    st = ma_profile_endpoint(profile, url, sizeof(url));
    if (st != MA_OK) return st;
    curl_easy_reset(curl);
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_2TLS);
    curl_easy_setopt(curl, CURLOPT_READFUNCTION, upload_cb);
    curl_easy_setopt(curl, CURLOPT_READDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, response_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, header_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, error);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 15000L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS,
                     profile->timeout_ms > 0 ? profile->timeout_ms : 60000L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "c-mini-agent/1");
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    headers = add_header(headers, "Content-Type: application/json");
    headers = add_header(headers, "Accept: text/event-stream");
    if (profile->api_key[0] && profile->auth_header[0] && !profile->auth_query) {
        int n = snprintf(auth, sizeof(auth), "%s: %s%s",
                         profile->auth_header, profile->auth_prefix,
                         profile->api_key);
        if (n < 0 || (size_t)n >= sizeof(auth)) {
            curl_slist_free_all(headers);
            return MA_ERR_OVERFLOW;
        }
        headers = add_header(headers, auth);
    }
    for (i = 0; i < profile->extra_header_count; i++) {
        if (header_prefix_eq(profile->extra_headers[i], "anthropic-version"))
            have_anthropic_version = 1;
        headers = add_header(headers, profile->extra_headers[i]);
    }
    if (profile->protocol == MA_PROTO_ANTHROPIC && !have_anthropic_version)
        headers = add_header(headers, "anthropic-version: 2023-06-01");
    if (!headers) return MA_ERR_NOMEM;
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);

    code = curl_easy_perform(curl);
    result->transport_code = (int)code;
    if (code == CURLE_OK && ctx.status == MA_OK && result->http_code < 400) {
        if (ma_agent_get_state(agent) == MA_STATE_AWAIT_RESP) {
            set_message(result, "provider stream ended before a completion sentinel");
            curl_slist_free_all(headers);
            return MA_ERR_PROTO;
        }
        drain_events(&ctx);
        curl_slist_free_all(headers);
        return MA_OK;
    }

    if (ctx.status != MA_OK) st = ctx.status;
    else if (result->http_code >= 400) st = MA_ERR_HTTP;
    else st = MA_ERR_NET;
    if (st == MA_ERR_HTTP && result->message[0]) {
        /* retain the provider response body for diagnosis */
    } else {
        set_message(result, error[0] ? error : curl_easy_strerror(code));
    }
    curl_slist_free_all(headers);
    return st;
}

ma_status ma_http_linux_init(ma_http_linux *client)
{
    if (!client) return MA_ERR_INVAL;
    memset(client, 0, sizeof(*client));
    client->handle = curl_easy_init();
    return client->handle ? MA_OK : MA_ERR_NOMEM;
}

void ma_http_linux_close(ma_http_linux *client)
{
    if (!client) return;
    if (client->handle) curl_easy_cleanup((CURL *)client->handle);
    memset(client, 0, sizeof(*client));
}

ma_status ma_http_linux_run(ma_http_linux *client, ma_agent *agent,
                            const ma_profile *profile,
                            ma_http_event_cb on_event, void *event_user,
                            ma_http_result *result)
{
    ma_http_result local;
    ma_status st;
    if (!client || !client->handle || !agent || !profile)
        return MA_ERR_INVAL;
    if (!result) result = &local;
    memset(result, 0, sizeof(*result));

    for (;;) {
        ma_state state = ma_agent_get_state(agent);
        if (state == MA_STATE_ERROR)
            return ma_agent_get_error(agent);
        if (state == MA_STATE_IDLE)
            return MA_OK;
        if (state == MA_STATE_EXEC_TOOLS) {
            st = ma_agent_step(agent);
            if (st == MA_OK || st == MA_AGAIN) {
                ma_http_ctx ctx;
                memset(&ctx, 0, sizeof(ctx));
                ctx.agent = agent;
                ctx.on_event = on_event;
                ctx.event_user = event_user;
                ctx.result = result;
                if (!drain_events(&ctx)) return MA_ERR_NET;
                continue;
            }
            return st;
        }
        if (state != MA_STATE_BUILD_REQ)
            return MA_ERR_STATE;

        result->http_code = 0;
        result->message[0] = '\0';
        result->requests++;
        st = perform_one((CURL *)client->handle, agent, profile,
                         on_event, event_user, result);
        if (st != MA_OK) return st;
    }
}
