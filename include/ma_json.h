/*
 * ma_json.h - dedicated single-pass streaming JSON parser for the agent core.
 *
 * Why it is fast in OUR workload (LLM SSE delta extraction):
 *   - True streaming FSM: each byte is touched exactly once, no backtracking,
 *     no re-scan, no token array, no DOM, zero allocation, zero copy for the
 *     common (escape-free) string case: spans point into the caller's chunk.
 *   - Arbitrary chunk boundaries are legal: mid-string, mid-escape, mid-\uXXXX,
 *     mid-number, mid-literal, and UTF-8 multibyte sequences split across feeds.
 *   - Escapes (incl. surrogate pairs) are decoded on the fly into a 4-byte
 *     internal buffer; the sink receives already-decoded UTF-8 fragments.
 *   - No recursion: explicit depth-bounded stack inside the parser struct,
 *     safe for 2KB MCU stacks. All state lives in the caller-owned struct.
 *
 * Sink contract:
 *   - Events are emitted synchronously inside ma_json_feed()/ma_json_finish().
 *   - ev->data is valid ONLY during the callback (points into the feed chunk,
 *     or into the parser's internal number/utf8 buffers). Copy if you keep it.
 *   - A string value may arrive as several STR_DATA fragments between
 *     STR_BEGIN / STR_END. Keys use the same events with MA_JF_KEY flag.
 *   - NUMBER: ev->data/len = raw text; if MA_JF_INT set, ev->i64 is the exact
 *     integer value (int64 range checked). Floats are delivered as raw text.
 */
#ifndef MA_JSON_H
#define MA_JSON_H

#include "ma_common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MA_JEV_OBJ_BEGIN = 1, MA_JEV_OBJ_END,
    MA_JEV_ARR_BEGIN,     MA_JEV_ARR_END,
    MA_JEV_STR_BEGIN,     MA_JEV_STR_DATA, MA_JEV_STR_END,
    MA_JEV_NUMBER,
    MA_JEV_TRUE, MA_JEV_FALSE, MA_JEV_NULL
} ma_json_evtype;

#define MA_JF_KEY 0x01u  /* STR_* belongs to an object key   */
#define MA_JF_INT 0x02u  /* NUMBER carries exact int64 value */

typedef struct {
    uint8_t        type;   /* ma_json_evtype                  */
    uint8_t        flags;  /* MA_JF_*                         */
    const uint8_t *data;   /* span, valid during callback only*/
    uint32_t       len;
    int64_t        i64;    /* integer value when MA_JF_INT    */
} ma_json_event;

typedef void (*ma_json_sink)(void *user, const ma_json_event *ev);

typedef enum {
    MA_JERR_NONE = 0,
    MA_JERR_SYNTAX,        /* unexpected byte                  */
    MA_JERR_DEPTH,         /* nesting > MA_MAX_DEPTH           */
    MA_JERR_ESCAPE,        /* bad escape / lone surrogate      */
    MA_JERR_NUMBER,        /* bad number grammar / too long    */
    MA_JERR_INT_RANGE,     /* integer literal overflows int64  */
    MA_JERR_TRUNCATED,     /* document incomplete at finish()  */
    MA_JERR_TRAILING       /* garbage after top-level value    */
} ma_json_err;

typedef struct {
    /* --- config (set by init) --- */
    ma_json_sink sink;             /* may be NULL: validate-only mode */
    void        *user;
    /* --- runtime state (opaque, but fixed-size & inspectable) --- */
    uint8_t  state;
    uint8_t  err;                  /* ma_json_err, sticky until reset */
    uint8_t  depth;
    uint8_t  str_is_key;
    uint8_t  lit_id, lit_pos;
    uint8_t  esc_pending;          /* escape char seen, awaiting 'u'? */
    uint8_t  uni_n;                /* hex digits collected (0..4)     */
    uint16_t uni_cp;
    uint16_t hi_sur;               /* pending high surrogate, 0=none  */
    uint8_t  num_len;
    uint8_t  num_buf[40];
    uint8_t  utf8_buf[4];
    uint32_t total;                /* bytes consumed since reset      */
    uint32_t err_off;              /* byte offset of error            */
    struct { uint8_t type; } stack[MA_MAX_DEPTH]; /* 0=obj 1=arr */
} ma_json;

/* Initialize / reset for one JSON document. No allocation. */
void ma_json_init(ma_json *p, ma_json_sink sink, void *user);
void ma_json_reset(ma_json *p);

/* Feed a chunk. Returns bytes consumed (== len unless error).
 * On error p->err / p->err_off are set and the parser is sticky-failed. */
uint32_t ma_json_feed(ma_json *p, const uint8_t *data, uint32_t len);

/* Signal end of document. Finalizes pending number, checks completeness.
 * Returns MA_OK or MA_ERR_JSON. */
ma_status ma_json_finish(ma_json *p);

#ifdef __cplusplus
}
#endif
#endif
