/* Linux terminal backend using the vendored termbox2 single header. */
#define TB_IMPL
#include "termbox2.h"
#include "ma_tui_terminal.h"
#include <stdint.h>
#include <unistd.h>

static uint16_t key_map(uint16_t key)
{
    switch (key) {
    case TB_KEY_ENTER: return MA_TUI_KEY_ENTER;
    case TB_KEY_ESC: return MA_TUI_KEY_ESC;
    case TB_KEY_TAB: return MA_TUI_KEY_TAB;
    case TB_KEY_BACKSPACE:
    case TB_KEY_BACKSPACE2: return MA_TUI_KEY_BACKSPACE;
    case TB_KEY_DELETE: return MA_TUI_KEY_DELETE;
    case TB_KEY_ARROW_UP: return MA_TUI_KEY_UP;
    case TB_KEY_ARROW_DOWN: return MA_TUI_KEY_DOWN;
    case TB_KEY_ARROW_LEFT: return MA_TUI_KEY_LEFT;
    case TB_KEY_ARROW_RIGHT: return MA_TUI_KEY_RIGHT;
    case TB_KEY_HOME: return MA_TUI_KEY_HOME;
    case TB_KEY_END: return MA_TUI_KEY_END;
    case TB_KEY_PGUP: return MA_TUI_KEY_PAGE_UP;
    case TB_KEY_PGDN: return MA_TUI_KEY_PAGE_DOWN;
    case TB_KEY_CTRL_C: return MA_TUI_KEY_CTRL_C;
    case TB_KEY_CTRL_J: return MA_TUI_KEY_CTRL_J;
    default: return MA_TUI_KEY_NONE;
    }
}

ma_status ma_tui_terminal_open(ma_tui_terminal *terminal)
{
    int rc;
    if (!terminal || !isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
        return MA_ERR_INVAL;
    rc = tb_init();
    if (rc != TB_OK)
        return MA_ERR_NET;
    terminal->platform = (void *)(uintptr_t)1;
    return ma_tui_terminal_size(terminal);
}

void ma_tui_terminal_close(ma_tui_terminal *terminal)
{
    if (terminal && terminal->platform) {
        tb_shutdown();
        terminal->platform = NULL;
    }
}

ma_status ma_tui_terminal_event(ma_tui_terminal *terminal,
                                ma_tui_event *event, uint32_t timeout_ms)
{
    struct tb_event ev;
    int rc = tb_peek_event(&ev, timeout_ms > INT32_MAX ?
                           INT32_MAX : (int)timeout_ms);
    (void)terminal;
    if (!event) return MA_ERR_INVAL;
    event->type = MA_TUI_EV_NONE;
    event->key = MA_TUI_KEY_NONE;
    event->mod = 0;
    event->ch = 0;
    if (rc == TB_ERR_NO_EVENT) return MA_OK;
    if (rc != TB_OK) return MA_ERR_NET;
    if (ev.type == TB_EVENT_RESIZE) {
        event->type = MA_TUI_EV_RESIZE;
        terminal->cols = (uint32_t)ev.w;
        terminal->rows = (uint32_t)ev.h;
        return MA_OK;
    }
    if (ev.type != TB_EVENT_KEY) return MA_OK;
    event->type = MA_TUI_EV_KEY;
    event->key = key_map(ev.key);
    event->ch = ev.ch;
    if (ev.mod & TB_MOD_ALT) event->mod |= MA_TUI_MOD_ALT;
    if (ev.mod & TB_MOD_CTRL) event->mod |= MA_TUI_MOD_CTRL;
    if (ev.mod & TB_MOD_SHIFT) event->mod |= MA_TUI_MOD_SHIFT;
    return MA_OK;
}

ma_status ma_tui_terminal_clear(ma_tui_terminal *terminal)
{
    (void)terminal;
    return tb_clear() == TB_OK ? MA_OK : MA_ERR_NET;
}

ma_status ma_tui_terminal_cell(ma_tui_terminal *terminal,
                               uint32_t x, uint32_t y, uint32_t ch,
                               ma_tui_attr attr)
{
    uintattr_t fg = TB_DEFAULT, bg = TB_DEFAULT;
    (void)terminal;
    switch (attr) {
    case MA_TUI_ATTR_DIM: fg = TB_HI_BLACK; break;
    case MA_TUI_ATTR_ACCENT: fg = TB_CYAN | TB_BOLD; break;
    case MA_TUI_ATTR_SELECTED: fg = TB_BLACK; bg = TB_WHITE; break;
    case MA_TUI_ATTR_USER: fg = TB_GREEN | TB_BOLD; break;
    case MA_TUI_ATTR_ERROR: fg = TB_RED | TB_BOLD; break;
    case MA_TUI_ATTR_TOOL: fg = TB_YELLOW | TB_BOLD; break;
    case MA_TUI_ATTR_HEADING: fg = TB_CYAN | TB_BOLD; break;
    case MA_TUI_ATTR_BOLD: fg = TB_DEFAULT | TB_BOLD; break;
    case MA_TUI_ATTR_CODE: fg = TB_YELLOW; bg = TB_HI_BLACK; break;
    case MA_TUI_ATTR_QUOTE: fg = TB_HI_BLACK; break;
    case MA_TUI_ATTR_LINK: fg = TB_BLUE | TB_UNDERLINE; break;
    default: break;
    }
    return tb_set_cell((int)x, (int)y, ch, fg, bg) == TB_OK ?
        MA_OK : MA_ERR_NET;
}

ma_status ma_tui_terminal_present(ma_tui_terminal *terminal)
{
    (void)terminal;
    return tb_present() == TB_OK ? MA_OK : MA_ERR_NET;
}

ma_status ma_tui_terminal_cursor(ma_tui_terminal *terminal,
                                 uint32_t x, uint32_t y, bool visible)
{
    (void)terminal;
    return (visible ? tb_set_cursor((int)x, (int)y) : tb_hide_cursor()) == TB_OK ?
        MA_OK : MA_ERR_NET;
}

ma_status ma_tui_terminal_size(ma_tui_terminal *terminal)
{
    if (!terminal) return MA_ERR_INVAL;
    terminal->cols = (uint32_t)tb_width();
    terminal->rows = (uint32_t)tb_height();
    return MA_OK;
}
