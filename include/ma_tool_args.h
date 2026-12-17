/* Small allocation-free JSON argument accessors for local tools. */
#ifndef MA_TOOL_ARGS_H
#define MA_TOOL_ARGS_H

#include "ma_common.h"

#ifdef __cplusplus
extern "C" {
#endif

ma_status ma_tool_args_string(const uint8_t *json, uint32_t len,
                              const char *key, bool required,
                              char *out, uint32_t cap);
ma_status ma_tool_args_u32(const uint8_t *json, uint32_t len,
                           const char *key, bool required,
                           uint32_t fallback, uint32_t *out);

#ifdef __cplusplus
}
#endif
#endif
