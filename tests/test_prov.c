/* test_prov.c - compat layer: Anthropic & Gemini request build + response parse,
 * driving the full agent ReAct loop over offline mock provider wire. */
#include "mini_agent.h"
#include "ma_prov.h"
#include <stdio.h>
#include <string.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static ma_status weather_fn(void *user, const uint8_t *args, uint32_t len, ma_tool_io *io)
{
    char tmp[256];
    (void)user;
    if (len >= sizeof(tmp)) return MA_ERR_OVERFLOW;
    memcpy(tmp, args, len); tmp[len] = 0;
    io->out_len = (uint32_t)snprintf((char *)io->out, io->out_cap, "sunny 25C (%s)", tmp);
    return MA_OK;
}
static const ma_tool_def tools[] = {
    { "get_weather", "Get weather",
      "{\"type\":\"object\",\"properties\":{\"city\":{\"type\":\"string\"}}}",
      weather_fn, NULL, NULL, NULL, NULL },
};

static const uint8_t sys[] = "You are helpful.";

/* ---- fixtures ---- */
static ma_msg slots[16];
static uint8_t text[4096], reqbuf[4096], line[2048], draft[4096], toolout[512];
static ma_event events[64];
static ma_pstream pstream;

static void cfg_for(ma_agent_cfg *cfg, uint8_t proto)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->msg_slots = slots; cfg->max_msgs = 16;
    cfg->text_buf = text; cfg->text_cap = sizeof(text);
    cfg->system_prompt = sys; cfg->system_len = sizeof(sys) - 1;
    cfg->model = "test-model";
    cfg->tools = tools; cfg->tool_count = 1;
    cfg->tool_out = toolout; cfg->tool_out_cap = sizeof(toolout);
    cfg->draft_buf = draft; cfg->draft_cap = sizeof(draft);
    cfg->req_buf = reqbuf; cfg->req_cap = sizeof(reqbuf);
    cfg->line_buf = line; cfg->line_cap = sizeof(line);
    cfg->events = events; cfg->event_cap = 64;
    cfg->protocol = proto;
    cfg->prov = &pstream;
    cfg->max_tokens = 1024;
}

/* ---- mock provider responses ---- */
static const char *anthropic_tool =
    "event: message_start\n"
    "data: {\"type\":\"message_start\",\"message\":{\"usage\":{\"input_tokens\":10}}}\n\n"
    "event: content_block_start\n"
    "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"tool_use\",\"id\":\"toolu_1\",\"name\":\"get_weather\",\"input\":{}}}\n\n"
    "event: content_block_delta\n"
    "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"{\\\"city\\\":\"}}\n\n"
    "event: content_block_delta\n"
    "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"input_json_delta\",\"partial_json\":\"\\\"Beijing\\\"}\"}}\n\n"
    "event: message_delta\n"
    "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"tool_use\"},\"usage\":{\"output_tokens\":5}}\n\n"
    "event: message_stop\n"
    "data: {\"type\":\"message_stop\"}\n\n";
static const char *anthropic_final =
    "event: content_block_start\n"
    "data: {\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}\n\n"
    "event: content_block_delta\n"
    "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"Sunny \"}}\n\n"
    "event: content_block_delta\n"
    "data: {\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"25C\"}}\n\n"
    "event: message_delta\n"
    "data: {\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"},\"usage\":{\"output_tokens\":3}}\n\n"
    "event: message_stop\n"
    "data: {\"type\":\"message_stop\"}\n\n";

static const char *gemini_tool =
    "data: {\"candidates\":[{\"content\":{\"parts\":[{\"functionCall\":{\"name\":\"get_weather\",\"args\":{\"city\":\"Beijing\"}}}],\"role\":\"model\"}}]}\n\n"
    "data: {\"candidates\":[{\"finishReason\":\"STOP\"}],\"usageMetadata\":{\"promptTokenCount\":10,\"candidatesTokenCount\":5}}\n\n";
static const char *gemini_final =
    "data: {\"candidates\":[{\"content\":{\"parts\":[{\"text\":\"Sunny \"}],\"role\":\"model\"}}]}\n\n"
    "data: {\"candidates\":[{\"content\":{\"parts\":[{\"text\":\"25C\"}],\"role\":\"model\"}}]}\n\n"
    "data: {\"candidates\":[{\"finishReason\":\"STOP\"}],\"usageMetadata\":{\"promptTokenCount\":12,\"candidatesTokenCount\":3}}\n\n";
static const char *gemini_parallel =
    "data: {\"candidates\":[{\"content\":{\"parts\":["
    "{\"functionCall\":{\"name\":\"get_weather\",\"args\":{\"city\":\"Beijing\"}}},"
    "{\"functionCall\":{\"name\":\"get_weather\",\"args\":{\"city\":\"Shanghai\"}}}"
    "],\"role\":\"model\"}}]}\n\n"
    "data: {\"candidates\":[{\"finishReason\":\"STOP\"}],\"usageMetadata\":{\"promptTokenCount\":10,\"candidatesTokenCount\":5}}\n\n";

typedef struct {
    char content[2048]; uint32_t content_len;
    char toolname[64]; int ntools;
    int done, err, rounds;
    char req[2][8192]; uint32_t req_len[2];
} out_t;

static void drain(ma_agent *a, out_t *o)
{
    ma_event ev;
    while (ma_agent_poll_event(a, &ev)) {
        if (ev.kind == MA_EV_DELTA) {
            if (o->content_len + ev.len < sizeof(o->content)) {
                memcpy(o->content + o->content_len, ev.data, ev.len);
                o->content_len += ev.len;
            }
        } else if (ev.kind == MA_EV_TOOL_BEGIN) {
            memcpy(o->toolname, ev.data, ev.len); o->toolname[ev.len] = 0; o->ntools++;
        } else if (ev.kind == MA_EV_DONE) o->done = 1;
        else if (ev.kind == MA_EV_ERROR) o->err = ev.code;
    }
}

static int valid_json(const char *s, uint32_t n)
{
    ma_json p;
    ma_json_init(&p, NULL, NULL);
    if (ma_json_feed(&p, (const uint8_t *)s, n) != n) return 0;
    return ma_json_finish(&p) == MA_OK;
}

static int drive(ma_agent *a, uint8_t proto, uint32_t slice, out_t *o)
{
    const char *tool_resp = proto == MA_PROTO_ANTHROPIC ? anthropic_tool : gemini_tool;
    const char *final_resp = proto == MA_PROTO_ANTHROPIC ? anthropic_final : gemini_final;
    int rounds = 0;
    for (;;) {
        uint8_t tmp[256];
        uint32_t n;
        ma_status st;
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
                ma_agent_request_pending(a) == 0) break;
            if (ma_agent_get_state(a) == MA_STATE_ERROR) return MA_ERR_STATE;
        }
        o->req[rounds][o->req_len[rounds]] = 0;
        if (!valid_json(o->req[rounds], o->req_len[rounds])) return -100;

        {
            const char *resp = strstr(o->req[rounds], "tool_result") ||
                               strstr(o->req[rounds], "functionResponse") ?
                               final_resp : tool_resp;
            uint32_t len = (uint32_t)strlen(resp), off = 0;
            while (off < len && ma_agent_get_state(a) == MA_STATE_AWAIT_RESP) {
                uint32_t want = slice < len - off ? slice : len - off;
                uint32_t got = ma_agent_feed_response(a, (const uint8_t *)resp + off, want);
                off += got;
                drain(a, o);
                if (got == 0) {
                    if (ma_agent_get_state(a) == MA_STATE_AWAIT_RESP) return -101;
                    break;
                }
            }
        }
        drain(a, o);
        if (ma_agent_get_state(a) == MA_STATE_ERROR) return MA_ERR_STATE;
        if (ma_agent_get_state(a) == MA_STATE_IDLE) { o->rounds = rounds + 1; return 0; }
        if (ma_agent_get_state(a) == MA_STATE_EXEC_TOOLS) {
            while (ma_agent_get_state(a) == MA_STATE_EXEC_TOOLS) {
                st = ma_agent_step(a);
                drain(a, o);
                if (st != MA_OK && st != MA_AGAIN) return st;
            }
            if (++rounds >= 2) return -102;
            continue;
        }
        return -103;
    }
}

static void test_protocol(uint8_t proto, const char *name)
{
    ma_agent a;
    ma_agent_cfg cfg;
    out_t o;
    cfg_for(&cfg, proto);
    CHECK(ma_agent_init(&a, &cfg) == MA_OK);
    memset(&o, 0, sizeof(o));
    CHECK(ma_agent_user(&a, (const uint8_t *)"weather?", 8) == MA_OK);
    CHECK(drive(&a, proto, 7, &o) == 0);
    CHECK(o.done && !o.err);
    CHECK(o.rounds == 2);
    CHECK(o.ntools == 1 && strcmp(o.toolname, "get_weather") == 0);
    CHECK(o.content_len == 9 && memcmp(o.content, "Sunny 25C", 9) == 0);
    /* round-2 request carries the tool result */
    if (proto == MA_PROTO_ANTHROPIC) {
        CHECK(strstr(o.req[0], "\"system\":\"You are helpful.\"") != NULL);
        CHECK(strstr(o.req[0], "\"max_tokens\":1024") != NULL);
        CHECK(strstr(o.req[0], "\"input_schema\":") != NULL);
        CHECK(strstr(o.req[0], "\"stream\":true") != NULL);
        CHECK(strstr(o.req[1], "\"tool_result\"") != NULL);
        CHECK(strstr(o.req[1], "\"tool_use_id\":\"toolu_1\"") != NULL);
    } else {
        CHECK(strstr(o.req[0], "\"systemInstruction\"") != NULL);
        CHECK(strstr(o.req[0], "\"functionDeclarations\"") != NULL);
        CHECK(strstr(o.req[0], "\"maxOutputTokens\":1024") != NULL);
        CHECK(strstr(o.req[1], "\"functionResponse\"") != NULL);
        CHECK(strstr(o.req[1], "\"name\":\"get_weather\"") != NULL);
    }
    printf("  [%s] content='%.*s' rounds=%d\n", name, (int)o.content_len, o.content, o.rounds);

    /* A later turn must serialize prior text-only assistants without touching
     * an empty tool-call slot. */
    {
        uint8_t request[8192];
        uint32_t request_len = 0;
        CHECK(ma_agent_user(&a, (const uint8_t *)"again", 5) == MA_OK);
        for (unsigned guard = 0;
             guard < 100 && ma_agent_get_state(&a) == MA_STATE_BUILD_REQ;
             guard++) {
            ma_status st = ma_agent_step(&a);
            CHECK(st == MA_OK || st == MA_AGAIN);
            request_len += ma_agent_read_request(&a, request + request_len,
                (uint32_t)sizeof(request) - request_len);
        }
        CHECK(request_len > 0);
        CHECK(ma_agent_get_state(&a) == MA_STATE_AWAIT_RESP);
        CHECK(valid_json((const char *)request, request_len));
    }

    /* fragmentation matrix */
    {
        static const uint32_t slices[] = { 1, 3, 7, 13, 4096 };
        for (unsigned i = 0; i < sizeof(slices)/sizeof(slices[0]); i++) {
            ma_agent b;
            out_t ob;
            cfg_for(&cfg, proto);
            CHECK(ma_agent_init(&b, &cfg) == MA_OK);
            memset(&ob, 0, sizeof(ob));
            CHECK(ma_agent_user(&b, (const uint8_t *)"weather?", 8) == MA_OK);
            CHECK(drive(&b, proto, slices[i], &ob) == 0);
            CHECK(ob.done && !ob.err && ob.content_len == 9);
        }
    }
}

static void test_gemini_parallel_tools(void)
{
    ma_agent a;
    ma_agent_cfg cfg;
    ma_event ev;
    out_t o;
    uint32_t request = 0, off, total;
    uint8_t tmp[256];
    cfg_for(&cfg, MA_PROTO_GEMINI);
    CHECK(ma_agent_init(&a, &cfg) == MA_OK);
    memset(&o, 0, sizeof(o));
    CHECK(ma_agent_user(&a, (const uint8_t *)"weather?", 8) == MA_OK);
    while (ma_agent_get_state(&a) == MA_STATE_BUILD_REQ) {
        ma_status st = ma_agent_step(&a);
        CHECK(st == MA_OK || st == MA_AGAIN);
        if (st != MA_OK && st != MA_AGAIN) break;
        request += ma_agent_read_request(&a, tmp, sizeof(tmp));
    }
    CHECK(request > 0 && ma_agent_get_state(&a) == MA_STATE_AWAIT_RESP);
    off = 0;
    total = (uint32_t)strlen(gemini_parallel);
    while (off < total) {
        uint32_t want = total - off < 7 ? total - off : 7;
        uint32_t got = ma_agent_feed_response(&a,
            (const uint8_t *)gemini_parallel + off, want);
        off += got;
        while (ma_agent_poll_event(&a, &ev)) {
            if (ev.kind == MA_EV_TOOL_BEGIN) o.ntools++;
        }
        if (got == 0) break;
    }
    CHECK(ma_agent_get_state(&a) == MA_STATE_EXEC_TOOLS);
    CHECK(ma_agent_step(&a) == MA_OK);
    while (ma_agent_poll_event(&a, &ev))
        if (ev.kind == MA_EV_TOOL_BEGIN) o.ntools++;
    CHECK(ma_agent_step(&a) == MA_OK);
    while (ma_agent_poll_event(&a, &ev))
        if (ev.kind == MA_EV_TOOL_BEGIN) o.ntools++;
    CHECK(o.ntools == 2);
    CHECK(ma_agent_get_state(&a) == MA_STATE_BUILD_REQ);
}

int main(void)
{
    test_protocol(MA_PROTO_ANTHROPIC, "anthropic");
    test_protocol(MA_PROTO_GEMINI, "gemini");
    test_gemini_parallel_tools();
    if (fails) { printf("test_prov: %d FAILURES\n", fails); return 1; }
    printf("test_prov: all passed\n");
    return 0;
}
