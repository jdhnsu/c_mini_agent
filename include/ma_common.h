/* ma_common.h - shared status codes & limits. Pure C99, no OS deps. */
#ifndef MA_COMMON_H
#define MA_COMMON_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MA_OK = 0,        /* success                                   */
    MA_AGAIN,         /* would block: out of space, call again     */
    MA_ERR_INVAL,     /* bad argument / config                     */
    MA_ERR_NOMEM,     /* injected pool too small                   */
    MA_ERR_FULL,      /* context window / arena cannot fit item    */
    MA_ERR_STATE,     /* operation not allowed in current state    */
    MA_ERR_JSON,      /* malformed JSON                            */
    MA_ERR_UTF8,      /* invalid UTF-8 input                       */
    MA_ERR_OVERFLOW,  /* fixed buffer exceeded (line/draft/event)  */
    MA_ERR_TOOL,      /* tool handler failed                       */
    MA_ERR_BUSY,      /* turn already in flight                    */
    MA_ERR_PROTO,     /* protocol violation (SSE / response)       */
    MA_ERR_NET,       /* host transport / TLS / HTTP setup failed  */
    MA_ERR_HTTP       /* provider returned an HTTP error response  */
} ma_status;

const char *ma_status_str(ma_status s);

/* Hard compile-time limits (keep structs small & bounded). */
#define MA_MAX_DEPTH      12   /* JSON nesting depth                */
#define MA_MAX_TOOL_CALLS 4    /* parallel tool calls per assistant */
#define MA_EVENT_PAYLOAD  96   /* bytes per event slot              */
#define MA_OFF_NONE       UINT32_MAX

/* Wire protocol dialects understood by the compat layer. */
typedef enum {
    MA_PROTO_OPENAI = 0,   /* OpenAI + all OpenAI-compatible endpoints */
    MA_PROTO_ANTHROPIC,
    MA_PROTO_GEMINI
} ma_protocol;

/* Validate UTF-8 (strict: no overlongs, no surrogates, <= U+10FFFF). */
bool ma_utf8_valid(const uint8_t *p, uint32_t len);

#ifdef __cplusplus
}
#endif
#endif
