/* test_json.c - streaming parser: fragmentation, escapes, numbers, errors. */
#include "ma_json.h"
#include "ma_route.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

/* ---- collector sink ---- */
typedef struct {
    uint8_t str[1024]; uint32_t slen;     /* last string value decoded */
    uint8_t key[256];  uint32_t klen;
    int64_t i64; uint8_t num_flags;
    uint8_t num_raw[64]; uint32_t num_len;
    int objs, arrs, strs, nums, bools, nulls;
    int in_str;
} collect;

static void csink(void *user, const ma_json_event *ev)
{
    collect *c = (collect *)user;
    switch (ev->type) {
    case MA_JEV_OBJ_BEGIN: c->objs++; break;
    case MA_JEV_ARR_BEGIN: c->arrs++; break;
    case MA_JEV_STR_BEGIN:
        c->strs++;
        if (ev->flags & MA_JF_KEY) { c->klen = 0; c->in_str = 2; }
        else { c->slen = 0; c->in_str = 1; }
        break;
    case MA_JEV_STR_DATA:
        if (c->in_str == 1) { memcpy(c->str + c->slen, ev->data, ev->len); c->slen += ev->len; }
        else if (c->in_str == 2) { memcpy(c->key + c->klen, ev->data, ev->len); c->klen += ev->len; }
        break;
    case MA_JEV_STR_END: c->in_str = 0; break;
    case MA_JEV_NUMBER:
        c->nums++; c->i64 = ev->i64; c->num_flags = ev->flags;
        memcpy(c->num_raw, ev->data, ev->len); c->num_len = ev->len;
        break;
    case MA_JEV_TRUE: case MA_JEV_FALSE: c->bools++; break;
    case MA_JEV_NULL: c->nulls++; break;
    default: break;
    }
}

static ma_status parse_sliced(const char *doc, uint32_t slice, collect *c,
                              ma_json *p_out)
{
    ma_json p;
    uint32_t len = (uint32_t)strlen(doc), off = 0;
    memset(c, 0, sizeof(*c));
    ma_json_init(&p, csink, c);
    while (off < len) {
        uint32_t n = slice ? slice : len - off;
        if (n > len - off) n = len - off;
        uint32_t got = ma_json_feed(&p, (const uint8_t *)doc + off, n);
        if (got != n) { if (p_out) *p_out = p; return MA_ERR_JSON; }
        off += n;
    }
    ma_status st = ma_json_finish(&p);
    if (p_out) *p_out = p;
    return st;
}

static void test_basic(void)
{
    static const uint32_t slices[] = { 0, 1, 2, 3, 5, 7, 13 };
    const char *doc = "{\"a\":[1,-2,3.5,true,false,null,{\"b\":\"c\"}],\"s\":\"hi\"}";
    for (unsigned i = 0; i < sizeof(slices)/sizeof(slices[0]); i++) {
        collect c; ma_json p;
        CHECK(parse_sliced(doc, slices[i], &c, &p) == MA_OK);
        CHECK(c.objs == 2 && c.arrs == 1 && c.nums == 3 &&
              c.bools == 2 && c.nulls == 1 && c.strs == 5);
        CHECK(c.slen == 2 && memcmp(c.str, "hi", 2) == 0);
    }
}

static void test_strings(void)
{
    /* escapes + BMP unicode + surrogate pair (U+1F600) + raw UTF-8 */
    const char *doc = "\"a\\\"b\\\\c\\/d\\b\\f\\n\\r\\t\\u0041\\u20ac\\ud83d\\ude00\xe4\xbd\xa0\xe5\xa5\xbd\"";
    const uint8_t want[] = "a\"b\\c/d\b\f\n\r\tA\xe2\x82\xac\xf0\x9f\x98\x80\xe4\xbd\xa0\xe5\xa5\xbd";
    for (uint32_t slice = 1; slice <= 9; slice++) {
        collect c; ma_json p;
        CHECK(parse_sliced(doc, slice, &c, &p) == MA_OK);
        CHECK(c.slen == sizeof(want) - 1);
        CHECK(memcmp(c.str, want, sizeof(want) - 1) == 0);
    }
}

static void test_numbers(void)
{
    struct { const char *doc; int is_int; int64_t v; } ok[] = {
        { "0", 1, 0 }, { "-0", 1, 0 }, { "123", 1, 123 }, { "-456", 1, -456 },
        { "9223372036854775807", 1, 9223372036854775807LL },
        { "-9223372036854775808", 1, (-9223372036854775807LL - 1) },
        { "3.14", 0, 0 }, { "1e3", 0, 0 }, { "-2.5E-7", 0, 0 },
        { "9223372036854775808", 0, 0 },  /* valid JSON, not int64 */
        { "1e999", 0, 0 },
    };
    for (unsigned i = 0; i < sizeof(ok)/sizeof(ok[0]); i++) {
        for (uint32_t slice = 1; slice <= 4; slice += 2) {
            collect c; ma_json p;
            CHECK(parse_sliced(ok[i].doc, slice, &c, &p) == MA_OK);
            CHECK(c.nums == 1);
            CHECK(!!(c.num_flags & MA_JF_INT) == ok[i].is_int);
            if (ok[i].is_int) CHECK(c.i64 == ok[i].v);
        }
    }
    const char *bad[] = { "01", "1.", ".5", "1e", "1e+", "+1", "-", "1.2.3",
                          "--1", "1a", "0x10", "1e2e3",
                          "99999999999999999999999999999999999999999999" };
    for (unsigned i = 0; i < sizeof(bad)/sizeof(bad[0]); i++) {
        collect c; ma_json p;
        CHECK(parse_sliced(bad[i], 1, &c, &p) != MA_OK);
    }
}

static void test_errors(void)
{
    const char *bad[] = {
        "", "{", "[", "{\"a\":}", "[1,]", "{a:1}", "{\"a\" 1}",
        "{\"a\":1,}", "\"unterminated", "{\"k\":\"\\x\"}",
        "{\"k\":\"\\ud800\"}", "{\"k\":\"\\udc00\"}",
        "{\"k\":\"\\ud800x\"}", "{\"k\":\"\\u00\"}", "{\"k\":\"\\uZZZZ\"}",
        "\"raw\ncontrol\"", "1 2", "{}x", "[1][2]", "tru", "nul", "fals",
        "{\"a\":truex}",
    };
    for (unsigned i = 0; i < sizeof(bad)/sizeof(bad[0]); i++) {
        collect c; ma_json p;
        CHECK(parse_sliced(bad[i], 1, &c, &p) != MA_OK);
        CHECK(p.err != 0);
    }
    /* depth limit */
    {
        char deep[MA_MAX_DEPTH * 2 + 8];
        uint32_t i;
        for (i = 0; i < MA_MAX_DEPTH + 1; i++) deep[i] = '[';
        for (i = 0; i < MA_MAX_DEPTH + 1; i++) deep[MA_MAX_DEPTH + 1 + i] = ']';
        deep[2 * (MA_MAX_DEPTH + 1)] = 0;
        collect c; ma_json p;
        CHECK(parse_sliced(deep, 3, &c, &p) != MA_OK);
        CHECK(p.err == MA_JERR_DEPTH);
    }
    /* exactly max depth is fine */
    {
        char deep[MA_MAX_DEPTH * 2 + 8];
        uint32_t i;
        for (i = 0; i < MA_MAX_DEPTH; i++) deep[i] = '[';
        for (i = 0; i < MA_MAX_DEPTH; i++) deep[MA_MAX_DEPTH + i] = ']';
        deep[2 * MA_MAX_DEPTH] = 0;
        collect c; ma_json p;
        CHECK(parse_sliced(deep, 3, &c, &p) == MA_OK);
    }
}

/* ---- router extraction under fragmentation ---- */
typedef struct { uint8_t buf[512]; uint32_t len; int64_t num; int hits; } rctx;
static void rsink(void *user, const ma_json_event *ev)
{
    rctx *r = (rctx *)user;
    if (ev->type == MA_JEV_STR_DATA) {
        memcpy(r->buf + r->len, ev->data, ev->len); r->len += ev->len;
    } else if (ev->type == MA_JEV_NUMBER) {
        r->num = ev->i64; r->hits++;
    }
}

static void test_router(void)
{
    const char *doc =
        "{\"id\":\"x\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"hello \\u4e16\\u754c\"},"
        "\"finish_reason\":null}],"
        "\"usage\":{\"prompt_tokens\":17,\"completion_tokens\":42}}";
    ma_route_path paths[3];
    rctx rc, ru, rf;
    memset(&rc, 0, sizeof(rc)); memset(&ru, 0, sizeof(ru)); memset(&rf, 0, sizeof(rf));

    memset(paths, 0, sizeof(paths));
    paths[0].nsteps = 4;
    paths[0].steps[0].kind = MA_RS_KEY; paths[0].steps[0].hash = ma_fnv1a("choices", 7); paths[0].steps[0].klen = 7;
    paths[0].steps[1].kind = MA_RS_ANY_INDEX;
    paths[0].steps[2].kind = MA_RS_KEY; paths[0].steps[2].hash = ma_fnv1a("delta", 5); paths[0].steps[2].klen = 5;
    paths[0].steps[3].kind = MA_RS_KEY; paths[0].steps[3].hash = ma_fnv1a("content", 7); paths[0].steps[3].klen = 7;
    paths[0].sink = rsink; paths[0].user = &rc;

    paths[1].nsteps = 2;
    paths[1].steps[0].kind = MA_RS_KEY; paths[1].steps[0].hash = ma_fnv1a("usage", 5); paths[1].steps[0].klen = 5;
    paths[1].steps[1].kind = MA_RS_KEY; paths[1].steps[1].hash = ma_fnv1a("completion_tokens", 17); paths[1].steps[1].klen = 17;
    paths[1].sink = rsink; paths[1].user = &ru;

    paths[2].nsteps = 3;
    paths[2].steps[0].kind = MA_RS_KEY; paths[2].steps[0].hash = ma_fnv1a("choices", 7); paths[2].steps[0].klen = 7;
    paths[2].steps[1].kind = MA_RS_INDEX; paths[2].steps[1].index = 0;
    paths[2].steps[2].kind = MA_RS_KEY; paths[2].steps[2].hash = ma_fnv1a("finish_reason", 13); paths[2].steps[2].klen = 13;
    paths[2].sink = rsink; paths[2].user = &rf;

    const uint8_t want[] = "hello \xe4\xb8\x96\xe7\x95\x8c";
    for (uint32_t slice = 1; slice <= 11; slice++) {
        ma_json p; ma_route r;
        uint32_t len = (uint32_t)strlen(doc), off = 0;
        rc.len = 0; ru.num = 0; ru.hits = 0; rf.len = 0;
        ma_route_init(&r, paths, 3);
        ma_json_init(&p, ma_route_sink_fn, &r);
        while (off < len) {
            uint32_t n = slice < len - off ? slice : len - off;
            CHECK(ma_json_feed(&p, (const uint8_t *)doc + off, n) == n);
            off += n;
        }
        CHECK(ma_json_finish(&p) == MA_OK);
        CHECK(rc.len == sizeof(want) - 1 && memcmp(rc.buf, want, rc.len) == 0);
        CHECK(ru.hits == 1 && ru.num == 42);
        CHECK(rf.len == 0); /* null finish_reason: no string data */
    }
}

int main(void)
{
    test_basic();
    test_strings();
    test_numbers();
    test_errors();
    test_router();
    if (fails) { printf("test_json: %d FAILURES\n", fails); return 1; }
    printf("test_json: all passed\n");
    return 0;
}
