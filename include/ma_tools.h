/*
 * ma_tools.h - compile-time static tool registry.
 *
 * defs: static const array in Flash/RODATA. name/description/schema are
 * NUL-terminated rodata strings; schema is a complete JSON object string
 * (the "parameters" object) emitted verbatim into requests.
 *
 * Handler contract (non-blocking, MCU-safe):
 *   - args: UTF-8 JSON arguments, contiguous, NOT NUL-terminated.
 *   - io->out: injected scratch buffer; handler writes result bytes and
 *     sets io->out_len (<= out_cap). Result becomes the tool message content.
 *   - return MA_OK on success; any other status => agent feeds an error
 *     string back to the model instead (ReAct recovery).
 *   - no malloc, no large stack arrays, no blocking I/O.
 */
#ifndef MA_TOOLS_H
#define MA_TOOLS_H

#include "ma_common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t *out;
    uint32_t out_cap;
    uint32_t out_len;                /* handler sets                     */
    uint8_t  progress;               /* 1 = out_len is progress, not final */
    int32_t  exit_code;              /* process exit status when finished  */
    uint32_t elapsed_ms;
    uint8_t  truncated;
} ma_tool_io;

typedef ma_status (*ma_tool_fn)(void *user, const uint8_t *args, uint32_t args_len,
                                ma_tool_io *io);
typedef ma_status (*ma_tool_validate_fn)(void *user,
                                         const uint8_t *args, uint32_t args_len,
                                         char *error, uint32_t error_cap);
typedef ma_status (*ma_tool_poll_fn)(void *user, ma_tool_io *io);
typedef void (*ma_tool_cancel_fn)(void *user);

typedef struct {
    const char *name;                /* <= 63 bytes, unique              */
    const char *description;
    const char *schema;              /* JSON object text                 */
    ma_tool_fn  fn;
    ma_tool_validate_fn validate;    /* optional                         */
    ma_tool_poll_fn poll;            /* NULL = synchronous               */
    ma_tool_cancel_fn cancel;        /* optional                         */
    void       *user;
} ma_tool_def;

typedef struct {
    const ma_tool_def *defs;
    uint32_t count;
} ma_tools;

const ma_tool_def *ma_tools_find(const ma_tools *t, const uint8_t *name, uint32_t len);

#ifdef __cplusplus
}
#endif
#endif
