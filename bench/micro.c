#define _POSIX_C_SOURCE 200809L
#include "mini_agent.h"
#include "ma_fast.h"
#include "jsmn.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

#define ITERS 500000
static const char *body =
    "{\"id\":\"chatcmpl-123\",\"object\":\"chat.completion.chunk\","
    "\"created\":1700000000,\"model\":\"gpt-4o-mini\","
    "\"choices\":[{\"index\":0,\"delta\":{\"content\":\"The quick brown fox "
    "jumps over the lazy dog. \"},\"finish_reason\":null}]}";
static char line[512];
static uint8_t acc[4096];
static uint32_t acc_len;
static uint8_t linebuf[1024];
static ma_sse sse;
static int32_t cur_tc;

static void b_content(void *u, const uint8_t *d, uint32_t n)
{ (void)u; memcpy(acc + acc_len, d, n); acc_len += n; }
static void n2(void *u, const uint8_t *d, uint32_t n) { (void)u;(void)d;(void)n; }
static void n3(void *u, uint32_t i, const uint8_t *d, uint32_t n) { (void)u;(void)i;(void)d;(void)n; }
static void n1(void *u) { (void)u; }
static void n4(void *u, int64_t v) { (void)u;(void)v; }
static void n5(void *u, ma_status s) { (void)u;(void)s; }
static const ma_sse_cb cb = {
    b_content, n2, n3, n3, n3, n2, n4, n4, n1, n5, NULL
};

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

int main(void)
{
    uint32_t blen = (uint32_t)strlen(body);
    snprintf(line, sizeof(line), "data: %s\n", body);
    uint32_t llen = (uint32_t)strlen(line);
    double t0, t1;

    ma_sse_init(&sse, linebuf, sizeof(linebuf), &cb, NULL);
    t0 = now();
    for (int i = 0; i < ITERS; i++) { acc_len = 0; ma_sse_feed(&sse, (const uint8_t *)line, llen); }
    t1 = now();
    printf("ma_sse_feed (full line) : %7.2f ns\n", (t1 - t0) * 1e9 / ITERS);

    t0 = now();
    for (int i = 0; i < ITERS; i++) { acc_len = 0; cur_tc = 0; ma_fast_chunk((const uint8_t *)body, blen, &cb, NULL, &cur_tc); }
    t1 = now();
    printf("ma_fast_chunk (body)    : %7.2f ns\n", (t1 - t0) * 1e9 / ITERS);

    t0 = now();
    for (int i = 0; i < ITERS; i++) {
        jsmn_parser jp; jsmntok_t toks[128];
        jsmn_init(&jp);
        jsmn_parse(&jp, body, blen, toks, 128);
    }
    t1 = now();
    printf("jsmn_parse only         : %7.2f ns\n", (t1 - t0) * 1e9 / ITERS);

    printf("acc_len=%u (sanity)\n", acc_len);
    return 0;
}
