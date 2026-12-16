/* Windows terminal backend placeholder. */
#include "ma_tui_terminal.h"

ma_status ma_tui_terminal_open(ma_tui_terminal *t) { (void)t; return MA_ERR_INVAL; }
void ma_tui_terminal_close(ma_tui_terminal *t) { (void)t; }
ma_status ma_tui_terminal_event(ma_tui_terminal *t, ma_tui_event *e,
                                 uint32_t timeout_ms)
{ (void)t; (void)e; (void)timeout_ms; return MA_ERR_INVAL; }
ma_status ma_tui_terminal_clear(ma_tui_terminal *t) { (void)t; return MA_ERR_INVAL; }
ma_status ma_tui_terminal_cell(ma_tui_terminal *t, uint32_t x, uint32_t y,
                                uint32_t ch, ma_tui_attr a)
{ (void)t; (void)x; (void)y; (void)ch; (void)a; return MA_ERR_INVAL; }
ma_status ma_tui_terminal_present(ma_tui_terminal *t) { (void)t; return MA_ERR_INVAL; }
ma_status ma_tui_terminal_cursor(ma_tui_terminal *t, uint32_t x, uint32_t y,
                                  bool visible)
{ (void)t; (void)x; (void)y; (void)visible; return MA_ERR_INVAL; }
ma_status ma_tui_terminal_size(ma_tui_terminal *t) { (void)t; return MA_ERR_INVAL; }
