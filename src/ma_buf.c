/* ma_buf.c - arena + fifo. memmove/memcpy only. */
#include "ma_buf.h"
#include <string.h>

void ma_arena_init(ma_arena *a, uint8_t *buf, uint32_t cap)
{
    a->buf = buf; a->cap = cap; a->used = 0;
}

uint32_t ma_arena_alloc(ma_arena *a, uint32_t len)
{
    uint32_t off;
    if (len == 0) return a->used;          /* empty span: valid, zero bytes */
    if (len > a->cap - a->used) return MA_OFF_NONE;
    off = a->used;
    a->used += len;
    return off;
}

void ma_arena_compact(ma_arena *a, uint32_t freed_prefix)
{
    if (freed_prefix == 0) return;
    if (freed_prefix >= a->used) { a->used = 0; return; }
    memmove(a->buf, a->buf + freed_prefix, a->used - freed_prefix);
    a->used -= freed_prefix;
}

void ma_fifo_init(ma_fifo *f, uint8_t *buf, uint32_t cap)
{
    f->buf = buf; f->cap = cap; f->rd = 0; f->count = 0;
}

uint32_t ma_fifo_free(const ma_fifo *f)  { return f->cap - f->count; }
uint32_t ma_fifo_count(const ma_fifo *f) { return f->count; }

uint32_t ma_fifo_write(ma_fifo *f, const uint8_t *data, uint32_t len)
{
    uint32_t n = ma_fifo_free(f);
    uint32_t wr, first;
    if (len < n) n = len;
    if (n == 0) return 0;
    wr = f->rd + f->count;
    if (wr >= f->cap) wr -= f->cap;
    first = f->cap - wr;
    if (first > n) first = n;
    memcpy(f->buf + wr, data, first);
    if (n > first) memcpy(f->buf, data + first, n - first);
    f->count += n;
    return n;
}

uint32_t ma_fifo_read(ma_fifo *f, uint8_t *dst, uint32_t cap)
{
    uint32_t n = f->count;
    uint32_t first;
    if (cap < n) n = cap;
    if (n == 0) return 0;
    first = f->cap - f->rd;
    if (first > n) first = n;
    memcpy(dst, f->buf + f->rd, first);
    if (n > first) memcpy(dst + first, f->buf, n - first);
    f->rd += n;
    if (f->rd >= f->cap) f->rd -= f->cap;
    f->count -= n;
    return n;
}
