/* ma_tui_terminal.h - platform terminal backend and normalized events. */
#ifndef MA_TUI_TERMINAL_H
#define MA_TUI_TERMINAL_H

#include "ma_common.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MA_TUI_EV_NONE = 0,
    MA_TUI_EV_KEY,
    MA_TUI_EV_RESIZE
} ma_tui_event_type;

typedef enum {
    MA_TUI_KEY_NONE = 0,
    MA_TUI_KEY_ENTER = 1,
    MA_TUI_KEY_ESC,
    MA_TUI_KEY_TAB,
    MA_TUI_KEY_BACKSPACE,
    MA_TUI_KEY_DELETE,
    MA_TUI_KEY_UP,
    MA_TUI_KEY_DOWN,
    MA_TUI_KEY_LEFT,
    MA_TUI_KEY_RIGHT,
    MA_TUI_KEY_HOME,
    MA_TUI_KEY_END,
    MA_TUI_KEY_PAGE_UP,
    MA_TUI_KEY_PAGE_DOWN,
    MA_TUI_KEY_CTRL_C = 0x03,
    MA_TUI_KEY_CTRL_J = 0x0a
} ma_tui_key;

enum {
    MA_TUI_MOD_ALT = 1,
    MA_TUI_MOD_SHIFT = 2,
    MA_TUI_MOD_CTRL = 4
};

typedef enum {
    MA_TUI_ATTR_NORMAL = 0,
    MA_TUI_ATTR_DIM = 1,
    MA_TUI_ATTR_ACCENT = 2,
    MA_TUI_ATTR_SELECTED = 3,
    MA_TUI_ATTR_USER = 4,
    MA_TUI_ATTR_ERROR = 5,
    MA_TUI_ATTR_TOOL = 6,
    MA_TUI_ATTR_HEADING = 7,
    MA_TUI_ATTR_BOLD = 8,
    MA_TUI_ATTR_CODE = 9,
    MA_TUI_ATTR_QUOTE = 10,
    MA_TUI_ATTR_LINK = 11
} ma_tui_attr;

typedef struct {
    uint8_t type;
    uint16_t key;
    uint8_t mod;
    uint32_t ch;
} ma_tui_event;

typedef struct {
    void *platform;
    uint32_t rows;
    uint32_t cols;
} ma_tui_terminal;

ma_status ma_tui_terminal_open(ma_tui_terminal *terminal);
void ma_tui_terminal_close(ma_tui_terminal *terminal);
ma_status ma_tui_terminal_event(ma_tui_terminal *terminal,
                                ma_tui_event *event, uint32_t timeout_ms);
ma_status ma_tui_terminal_clear(ma_tui_terminal *terminal);
ma_status ma_tui_terminal_cell(ma_tui_terminal *terminal,
                               uint32_t x, uint32_t y, uint32_t ch,
                               ma_tui_attr attr);
ma_status ma_tui_terminal_present(ma_tui_terminal *terminal);
ma_status ma_tui_terminal_cursor(ma_tui_terminal *terminal,
                                 uint32_t x, uint32_t y, bool visible);
ma_status ma_tui_terminal_size(ma_tui_terminal *terminal);

#ifdef __cplusplus
}
#endif
#endif
