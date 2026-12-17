/*
 * ma_tools_esp32.h - safe read-only ESP32 device tools for c_mini_agent.
 */
#ifndef MA_TOOLS_ESP32_H
#define MA_TOOLS_ESP32_H

#include "ma_tools.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Returns static const Flash-resident tool definitions and sets *count. */
const ma_tool_def *ma_tools_esp32_defs(uint32_t *count);

#ifdef __cplusplus
}
#endif
#endif
