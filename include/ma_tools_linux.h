/* Linux host tools. State is caller-owned; no global mutable state. */
#ifndef MA_TOOLS_LINUX_H
#define MA_TOOLS_LINUX_H

#include "ma_tools.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MA_BASH_COMMAND_MAX 4096
#define MA_BASH_OUTPUT_MAX 32768

typedef struct {
    char command[MA_BASH_COMMAND_MAX];
    char cwd[512];
    uint8_t output[MA_BASH_OUTPUT_MAX];
    uint32_t output_len;
    uint32_t progress_off;
    uint32_t timeout_ms;
    uint32_t max_output;
    uint32_t started_ms;
    int32_t pid;
    int32_t pipe_fd;
    int32_t exit_code;
    uint8_t active;
    uint8_t timed_out;
    uint8_t term_sent;
    uint8_t truncated;
} ma_linux_bash;

typedef struct {
    ma_linux_bash bash;
    ma_tool_def defs[4];
} ma_linux_tools;

/* Initializes a per-agent registry. Returned count is 4; definitions and
 * schemas live in RODATA, while process state lives in host. */
uint32_t ma_linux_tools_init(ma_linux_tools *host);

#ifdef __cplusplus
}
#endif
#endif
