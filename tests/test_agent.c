/* test_agent.c - offline Mock-LLM host: full ReAct closed loop.
 * PC-only test code (stdio allowed here; the core never uses it). */
#include "mini_agent.h"
#include <stdio.h>
#include <string.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

/* ------------------------------ local tools ------------------------------ */

static ma_status weather_fn(void *user, const uint8_t *args, uint32_t len, ma_tool_io *io)
{
    char tmp[256];
    const char *city;
    (void)user;
    if (len >= sizeof(tmp)) return MA_ERR_OVERFLOW;
    memcpy(tmp, args, len); tmp[len] = 0;
    city = strstr(tmp, "\"city\":\"");
    city = city ? city + 8 : "?";
    {
        char *end = strchr(city, '"');
        if (end) *end = 0;
    }
    io->out_len = (uint32_t)snprintf((char *)io->out, io->out_cap,
                                     "sunny, 25C, city=%s", city);
    return MA_OK;
}

static ma_status failing_fn(void *user, const uint8_t *args, uint32_t len, ma_tool_io *io)
{
    (void)user; (void)args; (void)len; (void)io;
    return MA_ERR_TOOL;
}

static const ma_tool_def tools[] = {
    { "get_weather", "Get current weather for a city",
      "{\"type\":\"object\",\"properties\":{\"city\":{\"type\":\"string\"}},\"required\":[\"city\"]}",
      weather_fn, NULL, NULL, NULL, NULL },
    { "always_fails", "A tool that always fails",
      "{\"type\":\"object\",\"properties\":{}}",
      failing_fn, NULL, NULL, NULL, NULL },
};

/* ------------------------------ mock LLM host ---------------------------- */

enum { SCEN_WEATHER = 0, SCEN_UNKNOWN, SCEN_FAILING, SCEN_PLAIN };

static void mock_response(int scen, const char *req, char *out, uint32_t cap)
{
    /* only look at the CURRENT turn: tool result after the last user msg */
    const char *p = req, *last_user = NULL, *q;
    int has_tool_result;
    while ((q = strstr(p, "\"role\":\"user\"")) != NULL) { last_user = q; p = q + 1; }
    has_tool_result = last_user && strstr(last_user, "\"role\":\"tool\"") != NULL;
    out[0] = 0;
    if (scen == SCEN_PLAIN) {
        snprintf(out, cap,
            "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"hi \"}}]}\n"
            "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"there\"},"
            "\"finish_reason\":\"stop\"}]}\n"
            "data: [DONE]\n");
    } else if (!has_tool_result) {
        const char *name = scen == SCEN_UNKNOWN ? "no_such_tool" :
                           scen == SCEN_FAILING ? "always_fails" : "get_weather";
        snprintf(out, cap,
            "data: {\"choices\":[{\"index\":0,\"delta\":{\"role\":\"assistant\","
            "\"tool_calls\":[{\"index\":0,\"id\":\"call_abc\",\"type\":\"function\","
            "\"function\":{\"name\":\"%s\",\"arguments\":\"\"}}]}}]}\n"
            "data: {\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":0,"
            "\"function\":{\"arguments\":\"{\\\"city\\\":\\\"Beijing\\\"}\"}}]},"
            "\"finish_reason\":\"tool_calls\"}]}\n"
            "data: [DONE]\n", name);
    } else {
        snprintf(out, cap,
            "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"\xe5\x8c\x97\xe4\xba\xac\xe4\xbb\x8a\xe5\xa4\xa9\xe6\x99\xb4\xef\xbc\x8c\"}}]}\n"
            "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"\\u0032\\u0035\\u00b0C\\u3002\"},"
            "\"finish_reason\":\"stop\"}]}\n"
            "data: {\"choices\":[],\"usage\":{\"prompt_tokens\":5,\"completion_tokens\":9}}\n"
            "data: [DONE]\n");
    }
}

/* ------------------------------ test harness ----------------------------- */

typedef struct {
    char content[4096]; uint32_t content_len;
    char tool_names[8][64]; int ntools;
    int tool_end_codes[8]; int nends;
    int done, err;
    char req[4][16384]; uint32_t req_len[4];
    int rounds;
} turn_out;

static void drain_events(ma_agent *a, turn_out *o)
{
    ma_event ev;
    while (ma_agent_poll_event(a, &ev)) {
        switch (ev.kind) {
        case MA_EV_DELTA:
            if (o->content_len + ev.len < sizeof(o->content)) {
                memcpy(o->content + o->content_len, ev.data, ev.len);
                o->content_len += ev.len;
            }
            break;
        case MA_EV_TOOL_BEGIN:
            if (o->ntools < 8) {
                memcpy(o->tool_names[o->ntools], ev.data, ev.len);
                o->tool_names[o->ntools][ev.len] = 0;
                o->ntools++;
            }
            break;
        case MA_EV_TOOL_END:
            if (o->nends < 8) o->tool_end_codes[o->nends++] = ev.code;
            break;
        case MA_EV_DONE: o->done = 1; break;
        case MA_EV_ERROR: o->err = ev.code; break;
        default: break;
        }
    }
}

static int validate_json(const char *s, uint32_t len)
{
    ma_json p;
    ma_json_init(&p, NULL, NULL);
    if (ma_json_feed(&p, (const uint8_t *)s, len) != len) return 0;
    return ma_json_finish(&p) == MA_OK;
}

/* Drive one full turn (any number of tool rounds). slice = feed chunk size. */
static int drive_turn(ma_agent *a, int scen, uint32_t slice, turn_out *o)
{
    char resp[8192];
    uint8_t tmp[512];
    int rounds = 0;

    for (;;) {
        ma_status st;
        uint32_t n;
        /* build + pull the whole request body */
        for (;;) {
            st = ma_agent_step(a);
            if (st != MA_OK && st != MA_AGAIN) return st;
            while ((n = ma_agent_read_request(a, tmp, sizeof(tmp))) > 0) {
                if (o->req_len[rounds] + n < sizeof(o->req[0])) {
                    memcpy(o->req[rounds] + o->req_len[rounds], tmp, n);
                    o->req_len[rounds] += n;
                }
            }
            if (ma_agent_get_state(a) == MA_STATE_AWAIT_RESP &&
                ma_agent_request_pending(a) == 0)
                break;
            if (ma_agent_get_state(a) == MA_STATE_ERROR) return MA_ERR_STATE;
        }
        o->req[rounds][o->req_len[rounds]] = 0;
        if (!validate_json(o->req[rounds], o->req_len[rounds])) return -100;

        mock_response(scen, o->req[rounds], resp, sizeof(resp));
        {
            uint32_t len = (uint32_t)strlen(resp), off = 0;
            while (off < len && ma_agent_get_state(a) == MA_STATE_AWAIT_RESP) {
                uint32_t want = slice < len - off ? slice : len - off;
                uint32_t got = ma_agent_feed_response(a, (const uint8_t *)resp + off, want);
                off += got;
                drain_events(a, o);
                if (got == 0) {
                    if (ma_agent_get_state(a) == MA_STATE_AWAIT_RESP) return -101;
                    break;
                }
            }
        }
        drain_events(a, o);
        if (ma_agent_get_state(a) == MA_STATE_ERROR) return MA_ERR_STATE;
        if (ma_agent_get_state(a) == MA_STATE_IDLE) { o->rounds = rounds + 1; return 0; }
        if (ma_agent_get_state(a) == MA_STATE_EXEC_TOOLS) {
            while (ma_agent_get_state(a) == MA_STATE_EXEC_TOOLS) {
                st = ma_agent_step(a);
                drain_events(a, o);
                if (st != MA_OK && st != MA_AGAIN) return st;
            }
            if (++rounds >= 4) return -102;
            continue;
        }
        return -103;
    }
}

/* ------------------------------ agent fixtures --------------------------- */

static const uint8_t sysprompt[] = "You are a helpful assistant.";

#define FIXTURE(name, nmsg, textcap, reqcap, evcap) \
    static ma_msg name##_slots[nmsg]; \
    static uint8_t name##_text[textcap]; \
    static uint8_t name##_req[reqcap]; \
    static uint8_t name##_line[512]; \
    static uint8_t name##_draft[4096]; \
    static uint8_t name##_toolout[512]; \
    static ma_event name##_events[evcap]; \
    static const ma_agent_cfg name##_cfg = { \
        name##_slots, nmsg, name##_text, textcap, \
        sysprompt, sizeof(sysprompt) - 1, "mock-model", \
        tools, 2, name##_toolout, 512, \
        name##_draft, 4096, name##_req, reqcap, \
        name##_line, 512, name##_events, evcap, 0, NULL, 0 }

FIXTURE(big, 32, 8192, 4096, 64);
FIXTURE(big2, 32, 8192, 4096, 64);
FIXTURE(small, 8, 512, 256, 16);

static void test_full_loop(void)
{
    ma_agent a;
    turn_out o;
    CHECK(ma_agent_init(&a, &big_cfg) == MA_OK);
    CHECK(ma_agent_get_state(&a) == MA_STATE_IDLE);

    memset(&o, 0, sizeof(o));
    CHECK(ma_agent_user(&a, (const uint8_t *)"\xe5\x8c\x97\xe4\xba\xac\xe5\xa4\xa9\xe6\xb0\x94\xe6\x80\x8e\xe4\xb9\x88\xe6\xa0\xb7?",
                        (uint32_t)strlen("\xe5\x8c\x97\xe4\xba\xac\xe5\xa4\xa9\xe6\xb0\x94\xe6\x80\x8e\xe4\xb9\x88\xe6\xa0\xb7?")) == MA_OK);
    CHECK(ma_agent_user(&a, (const uint8_t *)"x", 1) == MA_ERR_BUSY);
    CHECK(drive_turn(&a, SCEN_WEATHER, 7, &o) == 0);

    /* final content: raw UTF-8 + \u-escaped part assembled correctly */
    {
        const char *want = "\xe5\x8c\x97\xe4\xba\xac\xe4\xbb\x8a\xe5\xa4\xa9\xe6\x99\xb4\xef\xbc\x8c" "25\xc2\xb0" "C\xe3\x80\x82";
        CHECK(o.content_len == strlen(want));
        CHECK(memcmp(o.content, want, o.content_len) == 0);
    }
    CHECK(o.done == 1 && o.err == 0);
    CHECK(o.ntools == 1 && strcmp(o.tool_names[0], "get_weather") == 0);
    CHECK(o.nends == 1 && o.tool_end_codes[0] > 0);
    CHECK(o.rounds == 2);
    /* round 1 request: system + user + tools + stream */
    CHECK(strstr(o.req[0], "You are a helpful assistant.") != NULL);
    CHECK(strstr(o.req[0], "\"stream\":true") != NULL);
    CHECK(strstr(o.req[0], "\"max_tokens\":1024") != NULL);
    CHECK(strstr(o.req[0], "\"name\":\"get_weather\"") != NULL);
    CHECK(strstr(o.req[0], "\"required\":[\"city\"]") != NULL);
    /* round 2 request: assistant tool_calls + paired tool result */
    CHECK(strstr(o.req[1], "\"tool_calls\":[") != NULL);
    CHECK(strstr(o.req[1], "\"tool_call_id\":\"call_abc\"") != NULL);
    CHECK(strstr(o.req[1], "sunny, 25C, city=Beijing") != NULL);
    CHECK(a.prompt_tokens == 5 && a.completion_tokens == 9);
    CHECK(a.turns == 1 && a.tool_runs == 1);

    /* second turn on same instance */
    memset(&o, 0, sizeof(o));
    CHECK(ma_agent_user(&a, (const uint8_t *)"hello", 5) == MA_OK);
    CHECK(drive_turn(&a, SCEN_PLAIN, 3, &o) == 0);
    CHECK(o.content_len == 8 && memcmp(o.content, "hi there", 8) == 0);
    CHECK(a.turns == 2);
}

static void test_fragmentation_matrix(void)
{
    static const uint32_t slices[] = { 1, 2, 3, 5, 7, 11, 64, 4096 };
    for (unsigned i = 0; i < sizeof(slices)/sizeof(slices[0]); i++) {
        ma_agent a;
        turn_out o;
        CHECK(ma_agent_init(&a, &big_cfg) == MA_OK);
        memset(&o, 0, sizeof(o));
        CHECK(ma_agent_user(&a, (const uint8_t *)"weather?", 8) == MA_OK);
        CHECK(drive_turn(&a, SCEN_WEATHER, slices[i], &o) == 0);
        CHECK(o.done && !o.err && o.rounds == 2);
        CHECK(strstr(o.content, "25") != NULL);
    }
}

static void test_tool_recovery(void)
{
    ma_agent a;
    turn_out o;
    CHECK(ma_agent_init(&a, &big_cfg) == MA_OK);
    memset(&o, 0, sizeof(o));
    CHECK(ma_agent_user(&a, (const uint8_t *)"q", 1) == MA_OK);
    CHECK(drive_turn(&a, SCEN_UNKNOWN, 3, &o) == 0);
    CHECK(o.nends == 1 && o.tool_end_codes[0] < 0);
    CHECK(strstr(o.req[1], "unknown tool") != NULL);
    CHECK(o.done);

    ma_agent_reset(&a);
    memset(&o, 0, sizeof(o));
    CHECK(ma_agent_user(&a, (const uint8_t *)"q", 1) == MA_OK);
    CHECK(drive_turn(&a, SCEN_FAILING, 5, &o) == 0);
    CHECK(o.nends == 1 && o.tool_end_codes[0] == -MA_ERR_TOOL);
    CHECK(strstr(o.req[1], "tool error") != NULL);
}

static void test_small_pools_backpressure(void)
{
    /* tiny request FIFO + tiny event ring + slow consumer:
     * builder must pause/resume, SSE must backpressure, nothing lost. */
    ma_agent a;
    turn_out o;
    char longuser[401];
    memset(longuser, 'u', 400);
    longuser[400] = 0;
    CHECK(ma_agent_init(&a, &small_cfg) == MA_OK);
    memset(&o, 0, sizeof(o));
    CHECK(ma_agent_user(&a, (const uint8_t *)longuser, 400) == MA_OK);

    /* drive with a lazy consumer: only drain events when feed stalls */
    {
        char resp[8192];
        uint8_t tmp[64];
        int rounds = 0;
        for (;;) {
            ma_status st;
            uint32_t n;
            for (;;) {
                st = ma_agent_step(&a);
                CHECK(st == MA_OK || st == MA_AGAIN);
                while ((n = ma_agent_read_request(&a, tmp, sizeof(tmp))) > 0) {
                    if (o.req_len[rounds] + n < sizeof(o.req[0])) {
                        memcpy(o.req[rounds] + o.req_len[rounds], tmp, n);
                        o.req_len[rounds] += n;
                    }
                }
                if (ma_agent_get_state(&a) == MA_STATE_AWAIT_RESP &&
                    ma_agent_request_pending(&a) == 0) break;
            }
            o.req[rounds][o.req_len[rounds]] = 0;
            CHECK(validate_json(o.req[rounds], o.req_len[rounds]));
            mock_response(SCEN_WEATHER, o.req[rounds], resp, sizeof(resp));
            {
                uint32_t len = (uint32_t)strlen(resp), off = 0;
                while (off < len && ma_agent_get_state(&a) == MA_STATE_AWAIT_RESP) {
                    uint32_t got = ma_agent_feed_response(&a, (const uint8_t *)resp + off, len - off);
                    off += got;
                    if (got == 0) {
                        drain_events(&a, &o);   /* lazy consumer wakes up */
                        if (ma_agent_get_state(&a) != MA_STATE_AWAIT_RESP) break;
                    }
                }
            }
            drain_events(&a, &o);
            if (ma_agent_get_state(&a) == MA_STATE_IDLE) break;
            CHECK(ma_agent_get_state(&a) == MA_STATE_EXEC_TOOLS);
            while (ma_agent_get_state(&a) == MA_STATE_EXEC_TOOLS) {
                st = ma_agent_step(&a);
                if (st == MA_AGAIN) drain_events(&a, &o);
                else CHECK(st == MA_OK);
            }
            drain_events(&a, &o);
            CHECK(++rounds < 4);
        }
        CHECK(o.done && !o.err);
        CHECK(o.content_len > 0);
        CHECK(strstr(o.req[0], longuser) != NULL || o.req_len[0] > 400);
    }
}

static void test_eviction_pairing(void)
{
    ma_agent a;
    CHECK(ma_agent_init(&a, &small_cfg) == MA_OK);
    for (int t = 0; t < 12; t++) {
        turn_out o;
        char q[32];
        uint32_t qn = (uint32_t)snprintf(q, sizeof(q), "turn %d question", t);
        memset(&o, 0, sizeof(o));
        CHECK(ma_agent_user(&a, (const uint8_t *)q, qn) == MA_OK);
        CHECK(drive_turn(&a, SCEN_WEATHER, 7, &o) == 0);
        CHECK(o.done);
        /* window invariants: pairing + system prompt */
        {
            uint32_t i;
            for (i = 0; i < a.ctx.count; i++) {
                const ma_msg *m = ma_ctx_at_c(&a.ctx, i);
                if (m->role == MA_ROLE_TOOL) {
                    uint32_t j; int found = 0;
                    for (j = 0; j < i; j++) {
                        const ma_msg *p = ma_ctx_at_c(&a.ctx, j);
                        uint8_t k;
                        if (p->role != MA_ROLE_ASSISTANT) continue;
                        for (k = 0; k < p->tc_count; k++)
                            if (p->tc[k].id_len == m->tid_len &&
                                memcmp(a.ctx.arena.buf + p->tc[k].id_off,
                                       a.ctx.arena.buf + m->tid_off, m->tid_len) == 0)
                                found = 1;
                    }
                    CHECK(found);
                }
            }
            CHECK(a.ctx.sys == sysprompt);
        }
    }
    CHECK(a.turns == 12);
}

static void test_input_validation(void)
{
    ma_agent a;
    const uint8_t badutf[] = { 'a', 0xFF, 'b' };
    const uint8_t overlong[] = { 0xC0, 0x80 };
    CHECK(ma_agent_init(&a, &big_cfg) == MA_OK);
    CHECK(ma_agent_user(&a, badutf, 3) == MA_ERR_UTF8);
    CHECK(ma_agent_user(&a, overlong, 2) == MA_ERR_UTF8);
    CHECK(ma_agent_user(&a, NULL, 0) == MA_ERR_INVAL);
    CHECK(ma_agent_get_state(&a) == MA_STATE_IDLE);
    /* feed outside AWAIT_RESP is ignored */
    CHECK(ma_agent_feed_response(&a, (const uint8_t *)"x", 1) == 0);
}

static void test_multi_instance(void)
{
    ma_agent a, b;
    turn_out oa, ob;
    CHECK(ma_agent_init(&a, &big_cfg) == MA_OK);
    CHECK(ma_agent_init(&b, &big2_cfg) == MA_OK);
    memset(&oa, 0, sizeof(oa)); memset(&ob, 0, sizeof(ob));
    CHECK(ma_agent_user(&a, (const uint8_t *)"A", 1) == MA_OK);
    CHECK(ma_agent_user(&b, (const uint8_t *)"B", 1) == MA_OK);
    CHECK(drive_turn(&a, SCEN_PLAIN, 3, &oa) == 0);
    CHECK(drive_turn(&b, SCEN_PLAIN, 5, &ob) == 0);
    CHECK(oa.content_len == 8 && ob.content_len == 8);
    CHECK(strstr(oa.req[0], "\"A\"") != NULL);
    CHECK(strstr(ob.req[0], "\"B\"") != NULL);
}

int main(void)
{
    test_full_loop();
    test_fragmentation_matrix();
    test_tool_recovery();
    test_small_pools_backpressure();
    test_eviction_pairing();
    test_input_validation();
    test_multi_instance();
    if (fails) { printf("test_agent: %d FAILURES\n", fails); return 1; }
    printf("test_agent: all passed\n");
    return 0;
}
