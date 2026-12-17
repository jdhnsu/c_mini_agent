/*
 * ma_sse.h - SSE framing + OpenAI chat-completion chunk extraction.
 *
 * Fixed line buffer (injected). Each `data:` line is one JSON chunk;
 * `[DONE]` terminates the stream. Supports CRLF, comment lines, and
 * arbitrary feed fragmentation (a line may span many feeds).
 *
 * Backpressure: cb->room(user, need) is consulted before dispatching a
 * data line; if it returns false, ma_sse_feed() pauses and returns the
 * number of bytes consumed so far. The caller re-feeds the remainder
 * later. This keeps the event ring from overflowing without dropping data.
 *
 * Constraints:
 *   - one SSE data line must fit line_cap bytes (else MA_ERR_OVERFLOW);
 *     streaming chunks are small; do not use for non-streaming responses.
 *   - tool_call index must be in [0, MA_MAX_TOOL_CALLS).
 *   - string payloads may arrive in fragments; callbacks must append.
 */
#ifndef MA_SSE_H
#define MA_SSE_H

#include "ma_route.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void (*on_content)(void *user, const uint8_t *d, uint32_t len);
    void (*on_reasoning)(void *user, const uint8_t *d, uint32_t len);
    void (*on_tool_id)(void *user, uint32_t idx, const uint8_t *d, uint32_t len);
    void (*on_tool_name)(void *user, uint32_t idx, const uint8_t *d, uint32_t len);
    void (*on_tool_args)(void *user, uint32_t idx, const uint8_t *d, uint32_t len);
    void (*on_finish)(void *user, const uint8_t *d, uint32_t len);
    void (*on_prompt_tokens)(void *user, int64_t v);
    void (*on_completion_tokens)(void *user, int64_t v);
    void (*on_done)(void *user);
    void (*on_error)(void *user, ma_status st);
    bool (*room)(void *user, uint32_t need);   /* NULL = always room */
} ma_sse_cb;

enum {
    MA_SP_CONTENT = 0, MA_SP_REASONING, MA_SP_TC_INDEX, MA_SP_TC_ID, MA_SP_TC_NAME,
    MA_SP_TC_ARGS, MA_SP_FINISH, MA_SP_USAGE_IN, MA_SP_USAGE_OUT,
    MA_SP_COUNT
};

typedef struct {
    /* injected */
    uint8_t *line_buf;
    uint32_t line_cap;
    /* wiring */
    const ma_sse_cb *cb;
    void *user;
    /* runtime */
    uint32_t line_len;
    uint8_t  pend;                 /* complete line awaiting dispatch */
    uint8_t  err;                  /* sticky                          */
    uint8_t  bad;                  /* per-chunk protocol error        */
    int32_t  cur_tc;               /* tool_call index of current chunk*/
    ma_json  json;
    ma_route route;
    ma_route_path paths[MA_SP_COUNT];
} ma_sse;

void ma_sse_init(ma_sse *s, uint8_t *line_buf, uint32_t line_cap,
                 const ma_sse_cb *cb, void *user);
void ma_sse_reset(ma_sse *s);      /* clear stream state, keep wiring */

/* Returns bytes consumed. < len means: paused (room) or sticky error. */
uint32_t ma_sse_feed(ma_sse *s, const uint8_t *data, uint32_t len);

#ifdef __cplusplus
}
#endif
#endif
