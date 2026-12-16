/*
 * ma_ctx.h - conversation context manager (sliding window, paired eviction).
 *
 * Storage model:
 *   - System prompt: external rodata pointer, NEVER copied, must outlive ctx.
 *   - Message slots: injected fixed array used as a ring (head + count).
 *   - Text: injected linear arena; each message owns ONE contiguous blob
 *     (content / tool-call id+name+args / tool_call_id+result).
 *
 * Eviction rule (red line: tool_call and tool_result never split):
 *   Messages are grouped into turns: a group starts at a USER message and
 *   contains every following ASSISTANT/TOOL message up to the next USER.
 *   Under pressure (slots full or arena full) the OLDEST WHOLE GROUP is
 *   evicted, then the arena is compacted (O(live bytes) memmove) and all
 *   surviving offsets are rebased. The newest group (in-flight turn) is
 *   never evicted; if it alone cannot fit, the add fails with MA_ERR_FULL.
 *
 * Field constraints:
 *   seq        : monotonically increasing, stable across eviction/compaction.
 *   role       : MA_ROLE_*.
 *   *_off      : byte offset into arena; MA_OFF_NONE unused; off+len <= used.
 *   *_len      : 0 allowed (empty content); UTF-8 text, not NUL-terminated.
 *   tc_count   : 0..MA_MAX_TOOL_CALLS; slots [0,tc_count) must have name_len>0.
 *   tid_*      : TOOL role only; must reference a tool_call id in the window.
 */
#ifndef MA_CTX_H
#define MA_CTX_H

#include "ma_buf.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { MA_ROLE_USER = 0, MA_ROLE_ASSISTANT, MA_ROLE_TOOL } ma_role;

typedef struct {
    uint32_t id_off,   id_len;
    uint32_t name_off, name_len;
    uint32_t args_off, args_len;
} ma_tc_ref;

typedef struct {
    uint32_t  seq;
    uint8_t   role;                  /* ma_role                          */
    uint8_t   tc_count;              /* ASSISTANT only                   */
    uint32_t  blob_off, blob_len;    /* whole-message allocation         */
    uint32_t  content_off, content_len;
    ma_tc_ref tc[MA_MAX_TOOL_CALLS];
    uint32_t  tid_off, tid_len;      /* TOOL only: tool_call_id          */
} ma_msg;

/* Streaming assembly area for ONE assistant response (committed on finish).
 * Pointers are carved out of an injected scratch block by ma_agent_init. */
typedef struct {
    uint8_t *content; uint32_t content_cap, content_len;
    struct {
        uint8_t *id;   uint32_t id_cap,   id_len;
        uint8_t *name; uint32_t name_cap, name_len;
        uint8_t *args; uint32_t args_cap, args_len;
    } tc[MA_MAX_TOOL_CALLS];
    uint8_t tc_count;                /* max index seen + 1               */
} ma_draft;

typedef struct {
    ma_msg   *slots;                 /* injected array [max_msgs]        */
    uint32_t  max_msgs;              /* >= 2                             */
    uint32_t  head, count;
    ma_arena  arena;
    const uint8_t *sys;              /* rodata system prompt             */
    uint32_t  sys_len;
    uint32_t  next_seq;
} ma_ctx;

void ma_ctx_init(ma_ctx *c, ma_msg *slots, uint32_t max_msgs,
                 uint8_t *text_buf, uint32_t text_cap,
                 const uint8_t *sys, uint32_t sys_len);
void ma_ctx_clear(ma_ctx *c);

ma_msg       *ma_ctx_at(ma_ctx *c, uint32_t i);        /* i < count, ring order */
const ma_msg *ma_ctx_at_c(const ma_ctx *c, uint32_t i);
ma_msg       *ma_ctx_find(ma_ctx *c, uint32_t seq);    /* NULL if evicted */

ma_status ma_ctx_add_user(ma_ctx *c, const uint8_t *text, uint32_t len);
ma_status ma_ctx_add_assistant(ma_ctx *c, const ma_draft *d);
ma_status ma_ctx_add_tool_result(ma_ctx *c, const uint8_t *tid, uint32_t tid_len,
                                 const uint8_t *result, uint32_t result_len);

#ifdef __cplusplus
}
#endif
#endif
