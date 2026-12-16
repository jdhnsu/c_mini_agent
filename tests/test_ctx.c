/* test_ctx.c - sliding window, paired eviction, compaction integrity. */
#include "ma_ctx.h"
#include <stdio.h>
#include <string.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static ma_msg slots[8];
static uint8_t text[512];
static const uint8_t sys[] = "SYSTEM";

static void check_integrity(ma_ctx *c)
{
    uint32_t i;
    for (i = 0; i < c->count; i++) {
        const ma_msg *m = ma_ctx_at_c(c, i);
        CHECK(m->blob_off + m->blob_len <= c->arena.used);
        CHECK(m->content_off + m->content_len <= c->arena.used);
        if (m->role == MA_ROLE_TOOL) {
            CHECK(m->tid_off + m->tid_len <= c->arena.used);
            /* pairing: a preceding assistant in window must carry this id */
            uint32_t j; int found = 0;
            for (j = 0; j < i; j++) {
                const ma_msg *p = ma_ctx_at_c(c, j);
                uint8_t k;
                if (p->role != MA_ROLE_ASSISTANT) continue;
                for (k = 0; k < p->tc_count; k++)
                    if (p->tc[k].id_len == m->tid_len &&
                        memcmp(c->arena.buf + p->tc[k].id_off,
                               c->arena.buf + m->tid_off, m->tid_len) == 0)
                        found = 1;
            }
            CHECK(found);
        }
        if (m->role == MA_ROLE_ASSISTANT && m->tc_count) {
            /* every tool call must have its result in window */
            uint8_t k;
            for (k = 0; k < m->tc_count; k++) {
                uint32_t j; int found = 0;
                for (j = i + 1; j < c->count; j++) {
                    const ma_msg *p = ma_ctx_at_c(c, j);
                    if (p->role == MA_ROLE_TOOL && p->tid_len == m->tc[k].id_len &&
                        memcmp(c->arena.buf + p->tid_off,
                               c->arena.buf + m->tc[k].id_off, m->tid_len) == 0)
                        found = 1;
                }
                CHECK(found);
            }
        }
    }
}

int main(void)
{
    ma_ctx c;
    ma_ctx_init(&c, slots, 8, text, sizeof(text), sys, 6);

    /* fill several turns: user / assistant(tool_call) / tool / assistant */
    for (int turn = 0; turn < 12; turn++) {
        char ub[32], tb[64], id[16];
        uint32_t un, tn, idn;
        ma_draft d;
        uint8_t dbuf[256];
        un = (uint32_t)snprintf(ub, sizeof ub, "question %d", turn);
        CHECK(ma_ctx_add_user(&c, (const uint8_t *)ub, un) == MA_OK);

        memset(&d, 0, sizeof(d));
        d.content = dbuf; d.content_cap = 64;
        d.tc[0].id = dbuf + 64; d.tc[0].id_cap = 32;
        d.tc[0].name = dbuf + 96; d.tc[0].name_cap = 32;
        d.tc[0].args = dbuf + 128; d.tc[0].args_cap = 128;
        idn = (uint32_t)snprintf(id, sizeof id, "call_%d", turn);
        memcpy(d.tc[0].id, id, idn); d.tc[0].id_len = idn;
        memcpy(d.tc[0].name, "tool", 4); d.tc[0].name_len = 4;
        memcpy(d.tc[0].args, "{}", 2); d.tc[0].args_len = 2;
        d.tc_count = 1;
        CHECK(ma_ctx_add_assistant(&c, &d) == MA_OK);
        tn = (uint32_t)snprintf(tb, sizeof tb, "result for turn %d", turn);
        CHECK(ma_ctx_add_tool_result(&c, (const uint8_t *)id, idn,
                                     (const uint8_t *)tb, tn) == MA_OK);
        memset(&d, 0, sizeof(d));
        d.content = dbuf; d.content_cap = 64;
        memcpy(d.content, "final answer", 12); d.content_len = 12;
        CHECK(ma_ctx_add_assistant(&c, &d) == MA_OK);

        check_integrity(&c);
        CHECK(c.count <= 8);
        /* newest turn always present */
        CHECK(c.count >= 4);
        CHECK(ma_ctx_at_c(&c, c.count - 1)->content_len == 12);
    }
    /* system prompt untouched */
    CHECK(c.sys == sys && c.sys_len == 6);

    /* oversized single item must fail cleanly, not corrupt */
    {
        uint8_t big[600];
        memset(big, 'x', sizeof(big));
        CHECK(ma_ctx_add_user(&c, big, sizeof(big)) == MA_ERR_FULL);
        check_integrity(&c);
    }

    /* clear */
    ma_ctx_clear(&c);
    CHECK(c.count == 0 && c.arena.used == 0);
    CHECK(ma_ctx_add_user(&c, (const uint8_t *)"hi", 2) == MA_OK);
    check_integrity(&c);

    if (fails) { printf("test_ctx: %d FAILURES\n", fails); return 1; }
    printf("test_ctx: all passed\n");
    return 0;
}
