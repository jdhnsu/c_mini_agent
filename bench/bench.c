/* bench.c - delta-extraction throughput: ma_sse (streaming, zero-copy)
 * vs jsmn (generic tokenizer + token walk + strcmp + unescape copy)
 * vs cJSON (full DOM + malloc/free).
 * Workload A: typical small SSE chunks (~180B).
 * Workload B: large chunk (8KB content, ~12% escapes) - where DOM parsers
 *             pay allocation + full-copy + full-unescape costs.
 * PC-only benchmark; the core itself never uses stdio/time. */
#define _POSIX_C_SOURCE 200809L
#include "mini_agent.h"
#include "jsmn.h"
#include "cJSON.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

#define NLines 64
#define ITERS  300000
#define BIG_ITERS 60000

static char lines[NLines][512];
static uint32_t line_len[NLines];
static char bigline[16384];
static uint32_t biglen;

static uint8_t acc[16384];
static uint32_t acc_len;

static void build_corpus(void)
{
    for (int i = 0; i < NLines; i++) {
        const char *body;
        char buf[400];
        if (i % 4 == 3)
            body = "{\"choices\":[{\"index\":0,\"delta\":{\"tool_calls\":[{\"index\":0,"
                   "\"function\":{\"arguments\":\"{\\\"city\\\":\\\"Beijing\\\"}\"}}]}}]}";
        else if (i % 4 == 1)
            body = "{\"id\":\"chatcmpl-123\",\"object\":\"chat.completion.chunk\","
                   "\"choices\":[{\"index\":0,\"delta\":{\"content\":\"\\u4e16\\u754c hello "
                   "\\\"quoted\\\" \\ud83d\\ude00\"},\"finish_reason\":null}]}";
        else
            body = "{\"id\":\"chatcmpl-123\",\"object\":\"chat.completion.chunk\","
                   "\"created\":1700000000,\"model\":\"gpt-4o-mini\","
                   "\"choices\":[{\"index\":0,\"delta\":{\"content\":\"The quick brown fox "
                   "jumps over the lazy dog. \"},\"finish_reason\":null}]}";
        snprintf(buf, sizeof(buf), "data: %s\n", body);
        line_len[i] = (uint32_t)strlen(buf);
        memcpy(lines[i], buf, line_len[i]);
    }
    /* big chunk: 8KB content, sparse escapes (real LLM output is mostly
     * plain text with occasional newlines/quotes) */
    {
        char content[12000];
        uint32_t o = 0;
        for (int i = 0; i < 1000; i++) {
            memcpy(content + o, "abcdefgh", 8); o += 8;
            if (i % 32 == 0) { memcpy(content + o, "\\n", 2); o += 2; }
            else if (i % 32 == 16) { memcpy(content + o, "\\\"", 2); o += 2; }
        }
        content[o] = 0;
        biglen = (uint32_t)snprintf(bigline, sizeof(bigline),
            "data: {\"id\":\"chatcmpl-big\",\"choices\":[{\"index\":0,\"delta\":"
            "{\"content\":\"%s\"},\"finish_reason\":\"stop\"}]}\n", content);
    }
}

/* ------------------------- our parser path ------------------------- */
static uint8_t linebuf[16384];
static ma_sse sse;

static void b_content(void *u, const uint8_t *d, uint32_t n)
{
    (void)u;
    memcpy(acc + acc_len, d, n);
    acc_len += n;
}
static void b_noop(void *u) { (void)u; }
static void b_noop2(void *u, const uint8_t *d, uint32_t n) { (void)u; (void)d; (void)n; }
static void b_noop3(void *u, uint32_t i, const uint8_t *d, uint32_t n)
{ (void)u; (void)i; (void)d; (void)n; }
static void b_noop4(void *u, int64_t v) { (void)u; (void)v; }
static void b_noop5(void *u, ma_status s) { (void)u; (void)s; }
static const ma_sse_cb bench_cb = {
    b_content, b_noop2, b_noop3, b_noop3, b_noop3, b_noop2,
    b_noop4, b_noop4, b_noop, b_noop5, NULL
};

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static double run_ours(int big)
{
    double t0, t1;
    int iters = big ? BIG_ITERS : ITERS;
    ma_sse_init(&sse, linebuf, sizeof(linebuf), &bench_cb, NULL);
    t0 = now();
    for (int it = 0; it < iters; it++) {
        acc_len = 0;
        if (big) ma_sse_feed(&sse, (const uint8_t *)bigline, biglen);
        else {
            int i = it & (NLines - 1);
            ma_sse_feed(&sse, (const uint8_t *)lines[i], line_len[i]);
        }
    }
    t1 = now();
    return t1 - t0;
}

/* ------------------------- jsmn baseline ------------------------- */
static jsmntok_t toks[2048];

static int tok_eq(jsmntok_t *t, int i, const char *s, const char *doc)
{
    uint32_t n = (uint32_t)strlen(s);
    return t[i].type == JSMN_STRING && (uint32_t)(t[i].end - t[i].start) == n &&
           memcmp(doc + t[i].start, s, n) == 0;
}

static int skip_tok(jsmntok_t *t, int i)
{
    if (t[i].type == JSMN_OBJECT || t[i].type == JSMN_ARRAY) {
        int j = i + 1;
        for (int k = 0; k < t[i].size; k++) j = skip_tok(t, j);
        return j;
    }
    return i + 1;
}

static int obj_find(jsmntok_t *t, int obj, const char *key, const char *doc)
{
    int i = obj + 1;
    for (int k = 0; k < t[obj].size; k++) {
        if (tok_eq(t, i, key, doc)) return i + 1;
        i = skip_tok(t, i + 1);
    }
    return -1;
}

static uint32_t unescape_copy(const char *src, uint32_t n, uint8_t *dst)
{
    uint32_t o = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (src[i] != '\\') { dst[o++] = (uint8_t)src[i]; continue; }
        i++;
        switch (src[i]) {
        case 'n': dst[o++] = '\n'; break;
        case 't': dst[o++] = '\t'; break;
        case 'r': dst[o++] = '\r'; break;
        case 'b': dst[o++] = '\b'; break;
        case 'f': dst[o++] = '\f'; break;
        case 'u': {
            unsigned cp = 0;
            for (int k = 1; k <= 4; k++) {
                char c = src[i + k];
                cp <<= 4;
                if (c >= '0' && c <= '9') cp |= (unsigned)(c - '0');
                else if (c >= 'a' && c <= 'f') cp |= (unsigned)(c - 'a' + 10);
                else cp |= (unsigned)(c - 'A' + 10);
            }
            i += 4;
            if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 < n &&
                src[i + 1] == '\\' && src[i + 2] == 'u') {
                unsigned lo = 0;
                for (int k = 3; k <= 6; k++) {
                    char c = src[i + k];
                    lo <<= 4;
                    if (c >= '0' && c <= '9') lo |= (unsigned)(c - '0');
                    else if (c >= 'a' && c <= 'f') lo |= (unsigned)(c - 'a' + 10);
                    else lo |= (unsigned)(c - 'A' + 10);
                }
                i += 6;
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            }
            if (cp < 0x80) dst[o++] = (uint8_t)cp;
            else if (cp < 0x800) {
                dst[o++] = (uint8_t)(0xC0 | (cp >> 6));
                dst[o++] = (uint8_t)(0x80 | (cp & 0x3F));
            } else if (cp < 0x10000) {
                dst[o++] = (uint8_t)(0xE0 | (cp >> 12));
                dst[o++] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
                dst[o++] = (uint8_t)(0x80 | (cp & 0x3F));
            } else {
                dst[o++] = (uint8_t)(0xF0 | (cp >> 18));
                dst[o++] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
                dst[o++] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
                dst[o++] = (uint8_t)(0x80 | (cp & 0x3F));
            }
            break;
        }
        default: dst[o++] = (uint8_t)src[i]; break;
        }
    }
    return o;
}

static double run_jsmn(int big)
{
    double t0, t1;
    int iters = big ? BIG_ITERS : ITERS;
    t0 = now();
    for (int it = 0; it < iters; it++) {
        const char *doc;
        uint32_t n;
        if (big) { doc = bigline + 6; n = biglen - 7; }
        else { int i = it & (NLines - 1); doc = lines[i] + 6; n = line_len[i] - 7; }
        jsmn_parser jp;
        jsmn_init(&jp);
        int r = jsmn_parse(&jp, doc, n, toks, big ? 2048 : 128);
        if (r < 0) continue;
        int choices = obj_find(toks, 0, "choices", doc);
        if (choices < 0 || toks[choices].type != JSMN_ARRAY) continue;
        int elem = choices + 1;
        int delta = obj_find(toks, elem, "delta", doc);
        if (delta < 0) continue;
        int content = obj_find(toks, delta, "content", doc);
        acc_len = 0;
        if (content >= 0 && toks[content].type == JSMN_STRING) {
            acc_len = unescape_copy(doc + toks[content].start,
                                    (uint32_t)(toks[content].end - toks[content].start), acc);
        }
    }
    t1 = now();
    return t1 - t0;
}

/* ------------------------- cJSON DOM baseline ------------------------- */
static double run_cjson(int big)
{
    double t0, t1;
    int iters = big ? BIG_ITERS : ITERS;
    t0 = now();
    for (int it = 0; it < iters; it++) {
        const char *doc;
        uint32_t n;
        if (big) { doc = bigline + 6; n = biglen - 7; }
        else { int i = it & (NLines - 1); doc = lines[i] + 6; n = line_len[i] - 7; }
        cJSON *root = cJSON_ParseWithLength(doc, n);
        if (!root) continue;
        cJSON *choices = cJSON_GetObjectItemCaseSensitive(root, "choices");
        cJSON *elem = choices ? cJSON_GetArrayItem(choices, 0) : NULL;
        cJSON *delta = elem ? cJSON_GetObjectItemCaseSensitive(elem, "delta") : NULL;
        cJSON *content = delta ? cJSON_GetObjectItemCaseSensitive(delta, "content") : NULL;
        acc_len = 0;
        if (content && cJSON_IsString(content)) {
            uint32_t m = (uint32_t)strlen(content->valuestring);
            memcpy(acc, content->valuestring, m);
            acc_len = m;
        }
        cJSON_Delete(root);
    }
    t1 = now();
    return t1 - t0;
}

static void report(const char *name, int big, double bytes_per_item)
{
    int iters = big ? BIG_ITERS : ITERS;
    double ours = run_ours(big);
    double base = run_jsmn(big);
    double dom = run_cjson(big);
    double bytes = bytes_per_item * iters;
    printf("--- %s (%d items, %.1f MB) ---\n", name, iters, bytes / 1e6);
    printf("ma_sse (stream+fastscan) : %9.2f ns/item  %8.1f MB/s\n",
           ours * 1e9 / iters, bytes / ours / 1e6);
    printf("jsmn  (tokens+walk+copy) : %9.2f ns/item  %8.1f MB/s\n",
           base * 1e9 / iters, bytes / base / 1e6);
    printf("cJSON (DOM+malloc+free)  : %9.2f ns/item  %8.1f MB/s\n",
           dom * 1e9 / iters, bytes / dom / 1e6);
    printf("speedup vs jsmn: %5.1fx   vs cJSON: %5.1fx\n\n", base / ours, dom / ours);
}

int main(void)
{
    double avg = 0;
    build_corpus();
    for (int i = 0; i < NLines; i++) avg += line_len[i];
    report("A: small SSE chunks", 0, avg / NLines);
    report("B: large chunk (8KB content, sparse escapes)", 1, biglen);
    return 0;
}
