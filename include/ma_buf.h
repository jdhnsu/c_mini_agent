/* ma_buf.h - byte arena (context text) + byte FIFO (request output).
 * All memory is injected; zero malloc. */
#ifndef MA_BUF_H
#define MA_BUF_H

#include "ma_common.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Linear bump arena. Messages are allocated in order and evicted from the
 * front; ma_arena_compact() slides live bytes down after prefix eviction. */
typedef struct {
    uint8_t *buf;
    uint32_t cap;
    uint32_t used;
} ma_arena;

void     ma_arena_init(ma_arena *a, uint8_t *buf, uint32_t cap);
uint32_t ma_arena_alloc(ma_arena *a, uint32_t len); /* offset or MA_OFF_NONE */
void     ma_arena_compact(ma_arena *a, uint32_t freed_prefix);

/* Single-producer / single-consumer byte ring. */
typedef struct {
    uint8_t *buf;
    uint32_t cap;
    uint32_t rd;
    uint32_t count;
} ma_fifo;

void     ma_fifo_init(ma_fifo *f, uint8_t *buf, uint32_t cap);
uint32_t ma_fifo_free(const ma_fifo *f);
uint32_t ma_fifo_count(const ma_fifo *f);
uint32_t ma_fifo_write(ma_fifo *f, const uint8_t *data, uint32_t len); /* partial */
uint32_t ma_fifo_read(ma_fifo *f, uint8_t *dst, uint32_t cap);         /* partial */

#ifdef __cplusplus
}
#endif
#endif
