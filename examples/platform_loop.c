/* platform_loop.c - runnable example of the Sans-I/O host loop.
 *
 * Demonstrates how a platform adapter wires the core using the minimal
 * abstraction (connect/send/recv/close/millis). Here the "transport" is an
 * in-process Mock LLM so the example runs offline; a real adapter would swap
 * mock_send/mock_recv for socket/TLS calls WITHOUT touching the core.
 *
 * PC-only example code (stdio allowed). The core itself never uses stdio.
 * Build:  make example   (or compile examples/platform_loop.c with all src files)
 */
#include "mini_agent.h"
#include <stdio.h>
#include <string.h>

/* ---------------- a local tool ---------------- */
static ma_status weather_fn(void *user, const uint8_t *args, uint32_t len, ma_tool_io *io)
{
    char tmp[256];
    (void)user;
    if (len >= sizeof(tmp)) return MA_ERR_OVERFLOW;
    memcpy(tmp, args, len); tmp[len] = 0;
    io->out_len = (uint32_t)snprintf((char *)io->out, io->out_cap,
                                     "sunny, 25C (args=%s)", tmp);
    return MA_OK;
}
static const ma_tool_def tools[] = {
    { "get_weather", "Get current weather",
      "{\"type\":\"object\",\"properties\":{\"city\":{\"type\":\"string\"}}}",
      weather_fn, NULL, NULL, NULL, NULL },
};

/* ---------------- mock transport (stands in for socket/TLS) ---------------- */
static char req_acc[16384]; static uint32_t req_len;
static char resp[8192];     static uint32_t resp_len, resp_off;
static int round_no;

/* platform.send: accumulate the request body the core pulls */
static void mock_send(const uint8_t *buf, uint32_t n)
{
    if (req_len + n < sizeof(req_acc)) { memcpy(req_acc + req_len, buf, n); req_len += n; }
}

/* When the request is complete, the mock LLM produces an SSE response.
 * Round 1 -> tool_call; round 2 (has tool result) -> final answer. */
static void mock_finish_request(void)
{
    req_acc[req_len] = 0;
    int has_tool = strstr(req_acc, "\"role\":\"tool\"") != NULL;
    if (!has_tool) {
        resp_len = (uint32_t)snprintf(resp, sizeof(resp),
            "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"c1\","
            "\"function\":{\"name\":\"get_weather\",\"arguments\":\"{\\\"city\\\":\\\"Beijing\\\"}\"}}]}}]}\n"
            "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"tool_calls\"}]}\n"
            "data: [DONE]\n");
    } else {
        resp_len = (uint32_t)snprintf(resp, sizeof(resp),
            "data: {\"choices\":[{\"delta\":{\"content\":\"Beijing: sunny, 25C.\"}}]}\n"
            "data: {\"choices\":[{\"delta\":{},\"finish_reason\":\"stop\"}]}\n"
            "data: [DONE]\n");
    }
    resp_off = 0;
    req_len = 0;
    round_no++;
}

/* platform.recv: non-blocking, returns a fragment of the SSE response */
static uint32_t mock_recv(uint8_t *buf, uint32_t cap)
{
    uint32_t n = resp_len - resp_off;
    if (n == 0) return 0;
    if (n > cap) n = cap;
    if (n > 7) n = 7;                    /* force fragmentation on purpose */
    memcpy(buf, resp + resp_off, n);
    resp_off += n;
    return n;
}

/* ---------------- injected buffers ---------------- */
static ma_msg    slots[16];
static uint8_t   text[4096], reqbuf[2048], line[1024], draft[4096], toolout[512];
static ma_event  events[64];
static const uint8_t sys[] = "You are a helpful assistant.";

int main(void)
{
    ma_agent a;
    ma_agent_cfg cfg = {
        slots, 16, text, sizeof(text), sys, sizeof(sys) - 1, "mock-model",
        tools, 1, toolout, sizeof(toolout), draft, sizeof(draft),
        reqbuf, sizeof(reqbuf), line, sizeof(line), events, 64,
    };
    uint8_t buf[512];
    if (ma_agent_init(&a, &cfg) != MA_OK) { printf("init failed\n"); return 1; }

    const char *q = "What's the weather in Beijing?";
    if (ma_agent_user(&a, (const uint8_t *)q, (uint32_t)strlen(q)) != MA_OK) {
        printf("user failed\n"); return 1;
    }

    /* ---- the Sans-I/O host loop ---- */
    int sending = 1;
    for (int guard = 0; guard < 10000; guard++) {
        ma_agent_step(&a);

        /* pull request bytes -> send */
        uint32_t n = ma_agent_read_request(&a, buf, sizeof(buf));
        if (n) mock_send(buf, n);
        if (sending && ma_agent_get_state(&a) == MA_STATE_AWAIT_RESP &&
            ma_agent_request_pending(&a) == 0) {
            mock_finish_request();        /* request fully sent */
            sending = 0;
        }

        /* recv SSE bytes -> feed */
        n = mock_recv(buf, sizeof(buf));
        if (n) {
            uint32_t off = 0;
            while (off < n) {
                uint32_t got = ma_agent_feed_response(&a, buf + off, n - off);
                off += got;
                if (got == 0) break;      /* backpressure or state change */
            }
        }

        /* drain events */
        ma_event ev;
        while (ma_agent_poll_event(&a, &ev)) {
            if (ev.kind == MA_EV_DELTA) {
                printf("%.*s", (int)ev.len, ev.data);
            } else if (ev.kind == MA_EV_TOOL_BEGIN) {
                printf("\n[tool %.*s]\n", (int)ev.len, ev.data);
            } else if (ev.kind == MA_EV_DONE) {
                printf("\n[done: %.*s]\n", (int)ev.len, ev.data);
            } else if (ev.kind == MA_EV_ERROR) {
                printf("\n[error %d]\n", ev.code);
            }
        }

        if (ma_agent_get_state(&a) == MA_STATE_IDLE) break;
        if (ma_agent_get_state(&a) == MA_STATE_ERROR) { printf("agent error\n"); return 1; }
        /* a new tool round starts a new request */
        if (ma_agent_get_state(&a) == MA_STATE_BUILD_REQ) sending = 1;
    }
    printf("rounds=%d turns=%u tool_runs=%u\n", round_no, a.turns, a.tool_runs);
    return 0;
}
