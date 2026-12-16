/* ma_ctx.c - sliding-window context with whole-turn (paired) eviction. */
#include "ma_ctx.h"
#include <string.h>

void ma_ctx_init(ma_ctx *c, ma_msg *slots, uint32_t max_msgs,
                 uint8_t *text_buf, uint32_t text_cap,
                 const uint8_t *sys, uint32_t sys_len)
{
    memset(c, 0, sizeof(*c));
    c->slots = slots;
    c->max_msgs = max_msgs;
    ma_arena_init(&c->arena, text_buf, text_cap);
    c->sys = sys;
    c->sys_len = sys_len;
}

void ma_ctx_clear(ma_ctx *c)
{
    c->head = 0; c->count = 0; c->next_seq = 0;
    c->arena.used = 0;
}

ma_msg *ma_ctx_at(ma_ctx *c, uint32_t i)
{
    uint32_t idx = c->head + i;
    if (idx >= c->max_msgs) idx -= c->max_msgs;
    return &c->slots[idx];
}

const ma_msg *ma_ctx_at_c(const ma_ctx *c, uint32_t i)
{
    uint32_t idx = c->head + i;
    if (idx >= c->max_msgs) idx -= c->max_msgs;
    return &c->slots[idx];
}

ma_msg *ma_ctx_find(ma_ctx *c, uint32_t seq)
{
    uint32_t i;
    for (i = 0; i < c->count; i++) {
        ma_msg *m = ma_ctx_at(c, i);
        if (m->seq == seq) return m;
    }
    return NULL;
}

/* Evict the oldest whole turn-group. Never evicts the newest group. */
static ma_status evict_group(ma_ctx *c)
{
    uint32_t j = 1, freed, i;
    if (c->count == 0) return MA_ERR_FULL;
    while (j < c->count && ma_ctx_at(c, j)->role != MA_ROLE_USER) j++;
    if (j == c->count) return MA_ERR_FULL;   /* only the in-flight group left */

    freed = ma_ctx_at(c, j - 1)->blob_off + ma_ctx_at(c, j - 1)->blob_len;
    c->head += j;
    if (c->head >= c->max_msgs) c->head -= c->max_msgs;
    c->count -= j;

    ma_arena_compact(&c->arena, freed);
    for (i = 0; i < c->count; i++) {
        ma_msg *m = ma_ctx_at(c, i);
        uint8_t k;
        m->blob_off -= freed;
        m->content_off -= freed;
        for (k = 0; k < m->tc_count; k++) {
            m->tc[k].id_off -= freed;
            m->tc[k].name_off -= freed;
            m->tc[k].args_off -= freed;
        }
        if (m->role == MA_ROLE_TOOL) m->tid_off -= freed;
    }
    return MA_OK;
}

static ma_status make_room(ma_ctx *c, uint32_t need)
{
    if (need > c->arena.cap) return MA_ERR_FULL;
    while (c->count == c->max_msgs || c->arena.cap - c->arena.used < need) {
        ma_status st = evict_group(c);
        if (st != MA_OK) return st;
    }
    return MA_OK;
}

static ma_msg *push_slot(ma_ctx *c)
{
    uint32_t idx = c->head + c->count;
    ma_msg *m;
    if (idx >= c->max_msgs) idx -= c->max_msgs;
    m = &c->slots[idx];
    memset(m, 0, sizeof(*m));
    m->seq = c->next_seq++;
    c->count++;
    return m;
}

ma_status ma_ctx_add_user(ma_ctx *c, const uint8_t *text, uint32_t len)
{
    ma_status st = make_room(c, len);
    uint32_t off;
    ma_msg *m;
    if (st != MA_OK) return st;
    off = ma_arena_alloc(&c->arena, len);
    if (off == MA_OFF_NONE) return MA_ERR_FULL;
    if (len) memcpy(c->arena.buf + off, text, len);
    m = push_slot(c);
    m->role = MA_ROLE_USER;
    m->blob_off = off; m->blob_len = len;
    m->content_off = off; m->content_len = len;
    return MA_OK;
}

ma_status ma_ctx_add_assistant(ma_ctx *c, const ma_draft *d)
{
    uint32_t total = d->content_len, off, cur;
    uint8_t i;
    ma_status st;
    ma_msg *m;

    for (i = 0; i < d->tc_count; i++) {
        if (d->tc[i].name_len == 0) return MA_ERR_INVAL;
        total += d->tc[i].id_len + d->tc[i].name_len + d->tc[i].args_len;
    }
    st = make_room(c, total);
    if (st != MA_OK) return st;
    off = ma_arena_alloc(&c->arena, total);
    if (off == MA_OFF_NONE) return MA_ERR_FULL;

    m = push_slot(c);
    m->role = MA_ROLE_ASSISTANT;
    m->blob_off = off; m->blob_len = total;
    cur = off;
    if (d->content_len) {
        memcpy(c->arena.buf + cur, d->content, d->content_len);
        m->content_off = cur; m->content_len = d->content_len;
        cur += d->content_len;
    } else {
        m->content_off = cur; m->content_len = 0;
    }
    m->tc_count = d->tc_count;
    for (i = 0; i < d->tc_count; i++) {
        ma_tc_ref *t = &m->tc[i];
        t->id_off = cur;   t->id_len = d->tc[i].id_len;
        if (t->id_len) memcpy(c->arena.buf + cur, d->tc[i].id, t->id_len);
        cur += t->id_len;
        t->name_off = cur; t->name_len = d->tc[i].name_len;
        memcpy(c->arena.buf + cur, d->tc[i].name, t->name_len);
        cur += t->name_len;
        t->args_off = cur; t->args_len = d->tc[i].args_len;
        if (t->args_len) memcpy(c->arena.buf + cur, d->tc[i].args, t->args_len);
        cur += t->args_len;
    }
    return MA_OK;
}

ma_status ma_ctx_add_tool_result(ma_ctx *c, const uint8_t *tid, uint32_t tid_len,
                                 const uint8_t *result, uint32_t result_len)
{
    uint32_t total = tid_len + result_len, off;
    ma_status st;
    ma_msg *m;
    if (tid_len == 0) return MA_ERR_INVAL;
    st = make_room(c, total);
    if (st != MA_OK) return st;
    off = ma_arena_alloc(&c->arena, total);
    if (off == MA_OFF_NONE) return MA_ERR_FULL;
    memcpy(c->arena.buf + off, tid, tid_len);
    if (result_len) memcpy(c->arena.buf + off + tid_len, result, result_len);
    m = push_slot(c);
    m->role = MA_ROLE_TOOL;
    m->blob_off = off; m->blob_len = total;
    m->tid_off = off; m->tid_len = tid_len;
    m->content_off = off + tid_len; m->content_len = result_len;
    return MA_OK;
}
