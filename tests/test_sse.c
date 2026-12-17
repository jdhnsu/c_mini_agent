/* test_sse.c - SSE framing, chunk extraction, backpressure, fragmentation. */
#include "ma_sse.h"
#include <stdio.h>
#include <string.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

typedef struct {
    uint8_t content[2048]; uint32_t content_len;
    uint8_t reasoning[256]; uint32_t reasoning_len;
    uint8_t id[64]; uint32_t id_len;
    uint8_t name[64]; uint32_t name_len;
    uint8_t args[2048]; uint32_t args_len;
    uint8_t fin[32]; uint32_t fin_len;
    int64_t ptok, ctok;
    int done, err, tc_idx_seen;
    uint32_t room_allow;             /* 0 = unlimited */
    uint32_t room_calls;
} sctx;

static void app(uint8_t *b, uint32_t *l, uint32_t cap, const uint8_t *d, uint32_t n)
{
    if (*l + n <= cap) { memcpy(b + *l, d, n); *l += n; }
}
static void c_content(void *u, const uint8_t *d, uint32_t n) { sctx *c = u; app(c->content, &c->content_len, sizeof c->content, d, n); }
static void c_reasoning(void *u, const uint8_t *d, uint32_t n) { sctx *c = u; app(c->reasoning, &c->reasoning_len, sizeof c->reasoning, d, n); }
static void c_id(void *u, uint32_t i, const uint8_t *d, uint32_t n) { sctx *c = u; c->tc_idx_seen = (int)i; app(c->id, &c->id_len, sizeof c->id, d, n); }
static void c_name(void *u, uint32_t i, const uint8_t *d, uint32_t n) { sctx *c = u; (void)i; app(c->name, &c->name_len, sizeof c->name, d, n); }
static void c_args(void *u, uint32_t i, const uint8_t *d, uint32_t n) { sctx *c = u; (void)i; app(c->args, &c->args_len, sizeof c->args, d, n); }
static void c_fin(void *u, const uint8_t *d, uint32_t n) { sctx *c = u; app(c->fin, &c->fin_len, sizeof c->fin, d, n); }
static void c_ptok(void *u, int64_t v) { ((sctx *)u)->ptok = v; }
static void c_ctok(void *u, int64_t v) { ((sctx *)u)->ctok = v; }
static void c_done(void *u) { ((sctx *)u)->done = 1; }
static void c_err(void *u, ma_status st) { sctx *c = u; c->err = (int)st; }
static bool c_room(void *u, uint32_t need)
{
    sctx *c = u;
    c->room_calls++;
    return c->room_allow == 0 || c->room_allow >= need;
}

static const ma_sse_cb cb = {
    c_content, c_reasoning, c_id, c_name, c_args, c_fin,
    c_ptok, c_ctok, c_done, c_err, c_room
};

static const char *stream =
    ": keep-alive comment\r\n"
    "\r\n"
    "data: {\"id\":\"1\",\"choices\":[{\"index\":0,\"delta\":{\"role\":\"assistant\",\"content\":\"Hello \"}}]}\r\n"
    "\r\n"
    "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"\\u4e16\\u754c\\ud83d\\ude00\"},\"finish_reason\":null}]}\n"
    "\n"
    "data: {\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"call_abc\",\"type\":\"function\",\"function\":{\"name\":\"get_weather\",\"arguments\":\"\"}}]}}]}\n"
    "data: {\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\"{\\\"city\\\":\"}}]}}]}\n"
    "data: {\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\"\\\"Beijing\\\"}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n"
    "data: {\"choices\":[],\"usage\":{\"prompt_tokens\":11,\"completion_tokens\":22}}\n"
    "data: [DONE]\n";

static void test_stream(void)
{
    const uint8_t want_content[] = "Hello \xe4\xb8\x96\xe7\x95\x8c\xf0\x9f\x98\x80";
    const char *want_args = "{\"city\":\"Beijing\"}";
    for (uint32_t slice = 1; slice <= 17; slice++) {
        uint8_t line[512];
        ma_sse s;
        sctx c;
        uint32_t len = (uint32_t)strlen(stream), off = 0;
        memset(&c, 0, sizeof(c));
        ma_sse_init(&s, line, sizeof(line), &cb, &c);
        while (off < len) {
            uint32_t n = slice < len - off ? slice : len - off;
            uint32_t got = ma_sse_feed(&s, (const uint8_t *)stream + off, n);
            CHECK(got == n);
            CHECK(!c.err);
            off += n;
        }

        CHECK(c.content_len == sizeof(want_content) - 1);
        CHECK(memcmp(c.content, want_content, c.content_len) == 0);
        CHECK(c.id_len == 8 && memcmp(c.id, "call_abc", 8) == 0);
        CHECK(c.name_len == 11 && memcmp(c.name, "get_weather", 11) == 0);
        CHECK(c.args_len == strlen(want_args) && memcmp(c.args, want_args, c.args_len) == 0);
        CHECK(c.fin_len == 10 && memcmp(c.fin, "tool_calls", 10) == 0);
        CHECK(c.ptok == 11 && c.ctok == 22);
        CHECK(c.done == 1 && c.err == 0 && c.tc_idx_seen == 0);
    }
}

static void test_reasoning_content(void)
{
    const char *s =
        "data: {\"choices\":[{\"delta\":{\"reasoning_content\":\"thinking\"}}]}\n"
        "data: [DONE]\n";
    uint8_t line[256];
    ma_sse parser;
    sctx c;
    uint32_t got;
    memset(&c, 0, sizeof(c));
    ma_sse_init(&parser, line, sizeof(line), &cb, &c);
    got = ma_sse_feed(&parser, (const uint8_t *)s, (uint32_t)strlen(s));
    CHECK(got == strlen(s));
    CHECK(c.reasoning_len == 8 &&
          memcmp(c.reasoning, "thinking", 8) == 0);
    CHECK(c.done && !c.err);
}

static void test_backpressure(void)
{
    uint8_t line[512];
    ma_sse s;
    sctx c;
    uint32_t len = (uint32_t)strlen(stream), off = 0;
    memset(&c, 0, sizeof(c));
    c.room_allow = 9;                 /* too small for most data lines */
    ma_sse_init(&s, line, sizeof(line), &cb, &c);
    while (off < len) {
        uint32_t got = ma_sse_feed(&s, (const uint8_t *)stream + off, len - off);
        off += got;
        if (got == 0) {
            CHECK(c.room_calls > 0);
            c.room_allow = 0;         /* consumer drained: open the gate */
        }
    }
    CHECK(c.done == 1 && c.err == 0);
    CHECK(c.content_len > 0 && c.args_len > 0);
}

static void test_line_overflow(void)
{
    uint8_t line[32];
    ma_sse s;
    sctx c;
    const char *big = "data: {\"choices\":[{\"delta\":{\"content\":\"0123456789012345678901234567890123456789\"}}]}\n";
    memset(&c, 0, sizeof(c));
    ma_sse_init(&s, line, sizeof(line), &cb, &c);
    uint32_t got = ma_sse_feed(&s, (const uint8_t *)big, (uint32_t)strlen(big));
    CHECK(got < strlen(big));
    CHECK(c.err == MA_ERR_OVERFLOW);
    CHECK(ma_sse_feed(&s, (const uint8_t *)"x", 1) == 0); /* sticky */
}

static void test_bad_json(void)
{
    uint8_t line[256];
    ma_sse s;
    sctx c;
    const char *bad = "data: {\"choices\":[}\n";
    memset(&c, 0, sizeof(c));
    ma_sse_init(&s, line, sizeof(line), &cb, &c);
    ma_sse_feed(&s, (const uint8_t *)bad, (uint32_t)strlen(bad));
    CHECK(c.err == MA_ERR_JSON);
}

static void test_fast_fallback(void)
{
    uint8_t line[512];
    ma_sse s;
    sctx c;
    /* float usage forces generic fallback; content must still arrive ONCE */
    const char *doc =
        "data: {\"choices\":[{\"delta\":{\"content\":\"ok\"}}],"
        "\"usage\":{\"prompt_tokens\":1e1}}\n";
    memset(&c, 0, sizeof(c));
    ma_sse_init(&s, line, sizeof(line), &cb, &c);
    ma_sse_feed(&s, (const uint8_t *)doc, (uint32_t)strlen(doc));
    CHECK(c.err == 0);
    CHECK(c.content_len == 2 && memcmp(c.content, "ok", 2) == 0);
    CHECK(c.ptok == 0);   /* non-integer usage ignored by generic path too */

    /* escaped schema key: fast path decodes \u0063 -> 'c' */
    memset(&c, 0, sizeof(c));
    ma_sse_reset(&s);
    {
        const char *doc2 =
            "data: {\"choices\":[{\"delta\":{\"\\u0063ontent\":\"hi\"}}]}\n";
        ma_sse_feed(&s, (const uint8_t *)doc2, (uint32_t)strlen(doc2));
        CHECK(c.err == 0);
        CHECK(c.content_len == 2 && memcmp(c.content, "hi", 2) == 0);
    }

    /* malformed ESCAPE inside content: error, content delivered exactly once
     * (fast lane emits-then-fails => -2, no fallback re-parse) */
    memset(&c, 0, sizeof(c));
    ma_sse_reset(&s);
    {
        const char *doc3 =
            "data: {\"choices\":[{\"delta\":{\"content\":\"part\\x\"}}]}\n";
        ma_sse_feed(&s, (const uint8_t *)doc3, (uint32_t)strlen(doc3));
        CHECK(c.err == MA_ERR_JSON);
        CHECK(c.content_len == 4 && memcmp(c.content, "part", 4) == 0);
    }
}

/* Randomized fragmentation fuzz: feed the same stream with random chunk sizes
 * (1..13 bytes) across many seeds; extracted fields must always match. This
 * stresses cross-packet truncation mid-token / mid-escape / mid-UTF-8. */
static void test_random_fragmentation(void)
{
    const uint8_t want_content[] = "Hello \xe4\xb8\x96\xe7\x95\x8c\xf0\x9f\x98\x80";
    const char *want_args = "{\"city\":\"Beijing\"}";
    uint32_t seed = 12345;
    for (int trial = 0; trial < 300; trial++) {
        uint8_t line[512];
        ma_sse s;
        sctx c;
        uint32_t len = (uint32_t)strlen(stream), off = 0;
        memset(&c, 0, sizeof(c));
        ma_sse_init(&s, line, sizeof(line), &cb, &c);
        while (off < len) {
            seed = seed * 1103515245u + 12345u;
            uint32_t slice = 1 + (seed >> 16) % 13;
            uint32_t n = slice < len - off ? slice : len - off;
            uint32_t got = ma_sse_feed(&s, (const uint8_t *)stream + off, n);
            CHECK(got == n);
            CHECK(!c.err);
            off += n;
        }
        CHECK(c.content_len == sizeof(want_content) - 1);
        CHECK(memcmp(c.content, want_content, c.content_len) == 0);
        CHECK(c.args_len == strlen(want_args) && memcmp(c.args, want_args, c.args_len) == 0);
        CHECK(c.fin_len == 10 && memcmp(c.fin, "tool_calls", 10) == 0);
        CHECK(c.done == 1 && c.err == 0);
    }
}

int main(void)
{
    test_stream();
    test_backpressure();
    test_line_overflow();
    test_bad_json();
    test_fast_fallback();
    test_random_fragmentation();
    test_reasoning_content();
    if (fails) { printf("test_sse: %d FAILURES\n", fails); return 1; }
    printf("test_sse: all passed\n");
    return 0;
}
