/* ma_tui.h - common TUI state and rendering helpers. */
#ifndef MA_TUI_H
#define MA_TUI_H

#include "ma_config.h"
#include "ma_tui_terminal.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MA_TUI_TRANSCRIPT_CAP 32768
#define MA_TUI_INPUT_CAP 1024
#define MA_TUI_HISTORY_CAP 16

typedef enum {
    MA_TUI_INPUT_NONE = 0,
    MA_TUI_INPUT_SUBMIT,
    MA_TUI_INPUT_NEWLINE,
    MA_TUI_INPUT_CANCEL,
    MA_TUI_INPUT_EXIT
} ma_tui_input;

typedef struct {
    char name[48];
    char output[640];
    uint32_t output_len;
    int32_t code;
    uint8_t state;                  /* 0 unused, 1 running, 2 success, 3 error */
} ma_tui_tool_card;

typedef struct {
    ma_tui_terminal *terminal;
    const ma_profile *profile;
    char transcript[MA_TUI_TRANSCRIPT_CAP];
    char input[MA_TUI_INPUT_CAP];
    char history[MA_TUI_HISTORY_CAP][MA_TUI_INPUT_CAP];
    uint32_t transcript_len;
    uint32_t input_len;
    uint8_t assistant_open;
    uint8_t thought_open;
    uint8_t busy;
    int32_t scroll;
    int32_t history_pos;
    uint8_t follow_tail;
    uint32_t history_count;
    uint32_t history_cursor;
    ma_tui_tool_card tools[MA_MAX_TOOL_CALLS];
    uint8_t tool_card_count;
} ma_tui;

void ma_tui_init(ma_tui *ui, ma_tui_terminal *terminal);
void ma_tui_set_profile(ma_tui *ui, const ma_profile *profile);
ma_status ma_tui_append(ma_tui *ui, const char *text);
ma_status ma_tui_append_bytes(ma_tui *ui, const uint8_t *data, uint32_t len);
void ma_tui_message(ma_tui *ui, const char *prefix, const char *message);
void ma_tui_begin_assistant(ma_tui *ui);
void ma_tui_thought(ma_tui *ui, const uint8_t *data, uint32_t len);
void ma_tui_end_assistant(ma_tui *ui);
void ma_tui_clear(ma_tui *ui);
ma_status ma_tui_render(ma_tui *ui);
ma_tui_input ma_tui_input_byte(ma_tui *ui, uint8_t byte);
void ma_tui_history_push(ma_tui *ui, const char *text);
void ma_tui_scroll(ma_tui *ui, int32_t lines);
void ma_tui_jump_latest(ma_tui *ui);
void ma_tui_tool_begin(ma_tui *ui, uint8_t index,
                       const uint8_t *name, uint32_t len);
void ma_tui_tool_progress(ma_tui *ui, uint8_t index,
                          const uint8_t *data, uint32_t len);
void ma_tui_tool_end(ma_tui *ui, uint8_t index, int32_t code);
void ma_tui_tool_clear(ma_tui *ui);

/* Blocks until Enter, EOF, or Ctrl-C; out is an input-buffer view. */
ma_status ma_tui_read_line(ma_tui *ui, char **out, uint32_t *len);

#ifdef __cplusplus
}
#endif
#endif
