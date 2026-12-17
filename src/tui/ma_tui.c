#define _XOPEN_SOURCE 700
/* src/tui/ma_tui.c - cell-buffer chat view. */
#include "ma_tui.h"
#include <stdio.h>
#include <string.h>
#include <wchar.h>

static ma_status append_n(ma_tui *ui, const char *s, uint32_t len)
{
    if (!ui || !s) return MA_ERR_INVAL;
    if (len >= sizeof(ui->transcript) - ui->transcript_len) {
        uint32_t keep = sizeof(ui->transcript) / 2;
        uint32_t start = ui->transcript_len - keep;
        while (start < ui->transcript_len && ui->transcript[start] != '\n') start++;
        if (start < ui->transcript_len) start++;
        else start = ui->transcript_len - keep;
        memmove(ui->transcript, ui->transcript + start,
                ui->transcript_len - start);
        ui->transcript_len -= start;
    }
    if (len >= sizeof(ui->transcript) - ui->transcript_len)
        return MA_ERR_OVERFLOW;
    memcpy(ui->transcript + ui->transcript_len, s, len);
    ui->transcript_len += len;
    ui->transcript[ui->transcript_len] = '\0';
    return MA_OK;
}

void ma_tui_init(ma_tui *ui, ma_tui_terminal *terminal)
{
    memset(ui, 0, sizeof(*ui));
    ui->terminal = terminal;
    ui->follow_tail = 1;
    ui->history_pos = -1;
}

void ma_tui_set_profile(ma_tui *ui, const ma_profile *profile)
{
    ui->profile = profile;
}

ma_status ma_tui_append(ma_tui *ui, const char *text)
{
    return append_n(ui, text, (uint32_t)strlen(text));
}

ma_status ma_tui_append_bytes(ma_tui *ui, const uint8_t *data, uint32_t len)
{
    return append_n(ui, (const char *)data, len);
}

void ma_tui_message(ma_tui *ui, const char *prefix, const char *message)
{
    if (ui->assistant_open) ma_tui_end_assistant(ui);
    if (prefix && prefix[0]) {
        ma_tui_append(ui, prefix);
        ma_tui_append(ui, ": ");
    }
    ma_tui_append(ui, message ? message : "");
    ma_tui_append(ui, "\n");
}

void ma_tui_begin_assistant(ma_tui *ui)
{
    if (ui->thought_open) {
        ma_tui_append(ui, "\n");
        ui->thought_open = 0;
    }
    if (!ui->assistant_open) {
        ma_tui_append(ui, "Assistant: ");
        ui->assistant_open = 1;
    }
}

void ma_tui_thought(ma_tui *ui, const uint8_t *data, uint32_t len)
{
    if (ui->assistant_open) return;
    if (!ui->thought_open) {
        ma_tui_append(ui, "Thinking: ");
        ui->thought_open = 1;
    }
    ma_tui_append_bytes(ui, data, len);
}

void ma_tui_end_assistant(ma_tui *ui)
{
    if (ui->assistant_open) {
        ma_tui_append(ui, "\n");
        ui->assistant_open = 0;
    }
    if (ui->thought_open) {
        ma_tui_append(ui, "\n");
        ui->thought_open = 0;
    }
}

void ma_tui_clear(ma_tui *ui)
{
    ui->transcript_len = 0;
    ui->input_len = 0;
    ui->assistant_open = 0;
    ui->thought_open = 0;
    ui->transcript[0] = '\0';
    ui->input[0] = '\0';
    ui->scroll = 0;
    ui->follow_tail = 1;
}

static size_t next_wchar(const char *p, uint32_t rem, wchar_t *wc)
{
    mbstate_t state;
    size_t n;
    memset(&state, 0, sizeof(state));
    n = mbrtowc(wc, p, rem, &state);
    if (n == (size_t)-1 || n == (size_t)-2 || n == 0) {
        *wc = '?';
        return 1;
    }
    return n;
}

static int cell_width(wchar_t wc)
{
    int w = wcwidth(wc);
    return w < 0 ? 1 : w;
}

static ma_status put_char(ma_tui_terminal *terminal, uint32_t x, uint32_t y,
                          wchar_t wc, ma_tui_attr attr)
{
    if (wc < 0x20 || wc == 0x7f) wc = '?';
    return ma_tui_terminal_cell(terminal, x, y, (uint32_t)wc, attr);
}

static ma_status draw_text(ma_tui_terminal *terminal, uint32_t x, uint32_t y,
                           uint32_t width, const char *text, uint32_t len,
                           ma_tui_attr attr)
{
    uint32_t off = 0, col = x;
    ma_status st = MA_OK;
    while (off < len && col < x + width) {
        wchar_t wc;
        size_t n = next_wchar(text + off, len - off, &wc);
        int cw = cell_width(wc);
        if (cw > 0) {
            if (col + (uint32_t)cw > x + width) break;
            st = put_char(terminal, col, y, wc, attr);
            if (st != MA_OK) return st;
            col += (uint32_t)cw;
        }
        off += (uint32_t)n;
    }
    return MA_OK;
}

static ma_status fill_row(ma_tui_terminal *terminal, uint32_t x, uint32_t y,
                          uint32_t width, wchar_t wc, ma_tui_attr attr)
{
    uint32_t i;
    for (i = 0; i < width; i++) {
        ma_status st = put_char(terminal, x + i, y, wc, attr);
        if (st != MA_OK) return st;
    }
    return MA_OK;
}

static ma_tui_attr line_attr(const char *line, uint32_t remaining)
{
    if (remaining >= 4 && memcmp(line, "You:", 4) == 0) return MA_TUI_ATTR_USER;
    if (remaining >= 7 && memcmp(line, "Queued:", 7) == 0) return MA_TUI_ATTR_SELECTED;
    if (remaining >= 5 && memcmp(line, "Tool:", 5) == 0) return MA_TUI_ATTR_TOOL;
    if (remaining >= 6 && memcmp(line, "Error:", 6) == 0)
        return MA_TUI_ATTR_ERROR;
    if (remaining >= 7 && memcmp(line, "Request", 7) == 0)
        return MA_TUI_ATTR_ERROR;
    if (remaining >= 7 && memcmp(line, "System:", 7) == 0) return MA_TUI_ATTR_DIM;
    if (remaining >= 10 && memcmp(line, "Assistant:", 10) == 0)
        return MA_TUI_ATTR_NORMAL;
    return MA_TUI_ATTR_NORMAL;
}

static uint32_t paint_wrapped(ma_tui_terminal *terminal,
                              const char *text, uint32_t len,
                              uint32_t x, uint32_t y, uint32_t width,
                              uint32_t height, uint32_t first_row,
                              bool draw, bool markdown)
{
    uint32_t off = 0, col = 0, row = 0, line_start = 0;
    ma_tui_attr attr = line_attr(text, len);
    bool bold = false, inline_code = false, code_block = false;
    bool link = false;
    while (off < len) {
        wchar_t wc;
        size_t n;
        int cw;
        ma_tui_attr current = attr;

        if (markdown && off == line_start) {
            uint32_t end = off;
            while (end < len && text[end] != '\n') end++;
            if (len - off >= 10 && memcmp(text + off, "Assistant:", 10) == 0) {
                if (draw && row >= first_row && row < first_row + height)
                    (void)draw_text(terminal, x + col, y + row - first_row,
                                    width - col, text + off, 10, attr);
                col += 10;
                off += 10;
                if (off < end && text[off] == ' ') {
                    if (draw && row >= first_row && row < first_row + height &&
                        col < width)
                        (void)put_char(terminal, x + col,
                                       y + row - first_row, ' ', attr);
                    col++;
                    off++;
                }
                line_start = off;
            }
            if (end - off >= 3 && memcmp(text + off, "```", 3) == 0) {
                code_block = !code_block;
                off = end;
                continue;
            }
            if (code_block) {
                attr = MA_TUI_ATTR_CODE;
            } else {
                uint32_t hashes = 0, prefix = 0;
                while (hashes < 6 && off + hashes < end &&
                       text[off + hashes] == '#') hashes++;
                if (hashes && off + hashes < end &&
                    text[off + hashes] == ' ') {
                    attr = MA_TUI_ATTR_HEADING;
                    prefix = hashes + 1;
                } else if (off + 2 <= end &&
                           text[off] == '>' && text[off + 1] == ' ') {
                    wchar_t quote = 0x2502;
                    if (draw && row >= first_row &&
                        row < first_row + height && col < width)
                        (void)put_char(terminal, x + col, y + row - first_row,
                                       quote, MA_TUI_ATTR_QUOTE);
                    col++;
                    prefix = 2;
                    attr = MA_TUI_ATTR_QUOTE;
                    (void)prefix;
                } else if (off + 2 <= end &&
                           text[off] == '-' && text[off + 1] == ' ') {
                    if (draw && row >= first_row &&
                        row < first_row + height && col < width)
                        (void)put_char(terminal, x + col, y + row - first_row,
                                       0x2022, MA_TUI_ATTR_ACCENT);
                    col += 2;
                    off += 2;
                    line_start = off;
                } else if (end - off >= 3 && memcmp(text + off, "---", 3) == 0) {
                    uint32_t k;
                    if (draw && row >= first_row && row < first_row + height)
                        for (k = 0; k < width; k++)
                            (void)put_char(terminal, x + k,
                                           y + row - first_row,
                                           0x2500, MA_TUI_ATTR_DIM);
                    off = end;
                    continue;
                }
                if (prefix) {
                    off += prefix;
                    line_start = off;
                    if (col == 0 && prefix > 2) {
                        wchar_t marker = 0x25a0;
                        if (draw && row >= first_row &&
                            row < first_row + height)
                            (void)put_char(terminal, x, y + row - first_row,
                                           marker, MA_TUI_ATTR_ACCENT);
                        col = 2;
                    }
                }
            }
        }
        if (text[off] == '\n') {
            row++;
            col = 0;
            off++;
            line_start = off;
            attr = line_attr(text + line_start, len - line_start);
            bold = false;
            inline_code = false;
            link = false;
            continue;
        }
        if (markdown && !code_block && off + 2 <= len &&
            text[off] == '*' && text[off + 1] == '*') {
            bold = !bold;
            off += 2;
            continue;
        }
        if (markdown && !code_block && text[off] == '`') {
            inline_code = !inline_code;
            off++;
            continue;
        }
        if (markdown && !code_block && text[off] == ']' &&
            off + 1 < len && text[off + 1] == '(') {
            uint32_t close = off + 2;
            while (close < len && text[close] != ')') close++;
            if (close < len) {
                link = false;
                off = close + 1;
                continue;
            }
        }
        if (markdown && !code_block && text[off] == '[') {
            link = true;
            off++;
            continue;
        }
        n = next_wchar(text + off, len - off, &wc);
        cw = cell_width(wc);
        if (cw > 0 && col + (uint32_t)cw > width) {
            row++;
            col = 0;
        }
        current = code_block || inline_code ? MA_TUI_ATTR_CODE :
                  bold ? MA_TUI_ATTR_BOLD :
                  link ? MA_TUI_ATTR_LINK : attr;
        if (draw && row >= first_row && row < first_row + height &&
            col < width && cw > 0)
            (void)put_char(terminal, x + col, y + row - first_row,
                           wc, current);
        col += (uint32_t)(cw > 0 ? cw : 0);
        off += (uint32_t)n;
    }
    return row + 1;
}

ma_status ma_tui_render(ma_tui *ui)
{
    char left[192], right[128];
    uint32_t rows, cols, body_y, body_h, composer_y, composer_h;
    uint32_t visual_rows, first_row, title_len;
    int32_t card_index = -1;
    uint32_t i;
    const char *profile = ui->profile ? ui->profile->name : "none";
    const char *model = ui->profile ? ui->profile->model : "-";
    const char *status = ui->busy ? "thinking..." : "ready";
    ma_status st;

    st = ma_tui_terminal_clear(ui->terminal);
    if (st != MA_OK) return st;
    st = ma_tui_terminal_size(ui->terminal);
    if (st != MA_OK) return st;
    rows = ui->terminal->rows;
    cols = ui->terminal->cols;
    if (rows < 8 || cols < 30) {
        st = draw_text(ui->terminal, 0, 0, cols,
                       "Terminal too small (need 30x8)", 29, MA_TUI_ATTR_ERROR);
        return st == MA_OK ? ma_tui_terminal_present(ui->terminal) : st;
    }

    title_len = (uint32_t)snprintf(left, sizeof(left),
        " Mini Agent  %.*s / %.*s", MA_CFG_NAME_MAX - 1, profile,
        MA_CFG_MODEL_MAX - 1, model);
    if (title_len >= sizeof(left)) title_len = (uint32_t)sizeof(left) - 1;
    (void)snprintf(right, sizeof(right), "%s", status);
    st = fill_row(ui->terminal, 0, 0, cols, ' ', MA_TUI_ATTR_SELECTED);
    if (st == MA_OK)
        st = draw_text(ui->terminal, 1, 0, cols > 24 ? cols - 24 : 1,
                       left, title_len, MA_TUI_ATTR_SELECTED);
    if (st == MA_OK)
        st = draw_text(ui->terminal, cols > 18 ? cols - 18 : 0, 0,
                       18, right, (uint32_t)strlen(right), MA_TUI_ATTR_SELECTED);
    body_y = 2;
    composer_h = 3;
    composer_y = rows - 5;
    for (i = 0; i < ui->tool_card_count; i++)
        if (ui->tools[i].state) card_index = (int32_t)i;
    if (rows < 12) card_index = -1;
    body_h = (uint32_t)(rows - (card_index >= 0 ? 12 : 8));
    if (!body_h) body_h = 1;
    if (st == MA_OK)
        st = fill_row(ui->terminal, 0, 1, cols, 0x2500, MA_TUI_ATTR_DIM);
    visual_rows = paint_wrapped(ui->terminal, ui->transcript,
                                ui->transcript_len, 1, body_y,
                                cols > 2 ? cols - 2 : 1, body_h, 0, false, true);
    first_row = visual_rows > body_h + (uint32_t)(ui->scroll > 0 ? ui->scroll : 0) ?
        visual_rows - body_h - (uint32_t)(ui->scroll > 0 ? ui->scroll : 0) : 0;
    (void)paint_wrapped(ui->terminal, ui->transcript, ui->transcript_len,
                        1, body_y, cols > 2 ? cols - 2 : 1, body_h,
                        first_row, true, true);
    if (card_index >= 0) {
        ma_tui_tool_card *card = &ui->tools[card_index];
        uint32_t card_y = composer_y - 4;
        char title[96];
        int tn = snprintf(title, sizeof(title), "%s  %s",
            card->name[0] ? card->name : "tool",
            card->state == 1 ? "running..." :
            card->state == 2 ? "completed" : "failed");
        ma_tui_attr status_attr = card->state == 1 ? MA_TUI_ATTR_TOOL :
                                  card->state == 2 ? MA_TUI_ATTR_USER :
                                                     MA_TUI_ATTR_ERROR;
        if (tn < 0) tn = 0;
        if (st == MA_OK)
            st = fill_row(ui->terminal, 0, card_y, cols, 0x2500,
                          MA_TUI_ATTR_DIM);
        if (st == MA_OK)
            st = draw_text(ui->terminal, 1, card_y + 1,
                           cols > 2 ? cols - 2 : 1, title,
                           (uint32_t)tn < sizeof(title) ? (uint32_t)tn :
                           (uint32_t)sizeof(title) - 1, status_attr);
        if (st == MA_OK && card->output_len) {
            uint32_t rows_used = paint_wrapped(
                ui->terminal, card->output, card->output_len, 3, card_y + 2,
                cols > 4 ? cols - 4 : 1, 2, 0, false, false);
            uint32_t tail = rows_used > 2 ? rows_used - 2 : 0;
            (void)paint_wrapped(ui->terminal, card->output, card->output_len,
                3, card_y + 2, cols > 4 ? cols - 4 : 1, 2, tail, true, false);
        }
    }
    if (st == MA_OK)
        st = fill_row(ui->terminal, 0, composer_y - 1, cols, 0x2500,
                      MA_TUI_ATTR_DIM);
    if (st == MA_OK)
        st = draw_text(ui->terminal, 1, composer_y, cols > 2 ? cols - 2 : 1,
                       "> ", 2, MA_TUI_ATTR_ACCENT);
    if (st == MA_OK) {
        (void)paint_wrapped(ui->terminal, ui->input, ui->input_len,
                            3, composer_y, cols > 4 ? cols - 4 : 1,
                            composer_h, 0, true, false);
    }
    if (st == MA_OK) {
        const char *help =
            " Enter send  Alt+Enter newline  Up/Down history  PgUp/PgDn scroll  Esc cancel  /help";
        st = draw_text(ui->terminal, 1, rows - 2, cols > 2 ? cols - 2 : 1,
                       help, (uint32_t)strlen(help), MA_TUI_ATTR_DIM);
    }
    if (st != MA_OK) return st;
    {
        uint32_t off = 0, col = 0;
        uint32_t content_width = cols > 4 ? cols - 4 : 1;
        uint32_t cursor_y = composer_y;
        while (off < ui->input_len) {
            wchar_t wc;
            size_t n;
            int width;
            if (ui->input[off] == '\n') {
                col = 0;
                cursor_y++;
                off++;
                continue;
            }
            n = next_wchar(ui->input + off, ui->input_len - off, &wc);
            width = cell_width(wc);
            if (width > 0 && col + (uint32_t)width > content_width) {
                col = 0;
                cursor_y++;
            }
            if (width > 0) col += (uint32_t)width;
            off += (uint32_t)n;
        }
        st = ma_tui_terminal_cursor(ui->terminal, 3 + col,
            cursor_y < rows - 2 ? cursor_y : rows - 2, true);
    }
    return st == MA_OK ? ma_tui_terminal_present(ui->terminal) : st;
}

void ma_tui_history_push(ma_tui *ui, const char *text)
{
    uint32_t at = ui->history_count % MA_TUI_HISTORY_CAP;
    (void)snprintf(ui->history[at], sizeof(ui->history[at]), "%s", text);
    ui->history_count++;
    ui->history_cursor = ui->history_count;
    ui->history_pos = -1;
}

void ma_tui_scroll(ma_tui *ui, int32_t lines)
{
    if (ui->scroll > 10000 - lines) ui->scroll = 10000;
    else ui->scroll += lines;
    if (ui->scroll < 0) ui->scroll = 0;
    ui->follow_tail = ui->scroll == 0;
}

void ma_tui_jump_latest(ma_tui *ui)
{
    ui->scroll = 0;
    ui->follow_tail = 1;
}

void ma_tui_tool_begin(ma_tui *ui, uint8_t index,
                       const uint8_t *name, uint32_t len)
{
    ma_tui_tool_card *card;
    if (index >= MA_MAX_TOOL_CALLS) return;
    if (index == 0) {
        uint32_t i;
        for (i = 0; i < MA_MAX_TOOL_CALLS; i++)
            memset(&ui->tools[i], 0, sizeof(ui->tools[i]));
        ui->tool_card_count = 0;
    }
    card = &ui->tools[index];
    memset(card, 0, sizeof(*card));
    if (len >= sizeof(card->name)) len = (uint32_t)sizeof(card->name) - 1;
    memcpy(card->name, name, len);
    card->name[len] = '\0';
    card->state = 1;
    if (ui->tool_card_count <= index) ui->tool_card_count = index + 1;
}

void ma_tui_tool_progress(ma_tui *ui, uint8_t index,
                          const uint8_t *data, uint32_t len)
{
    ma_tui_tool_card *card;
    uint32_t keep;
    if (index >= MA_MAX_TOOL_CALLS || !len) return;
    card = &ui->tools[index];
    if (!card->state) card->state = 1;
    if (len >= sizeof(card->output) - 1) {
        data += len - (sizeof(card->output) - 1);
        len = (uint32_t)sizeof(card->output) - 1;
        card->output_len = 0;
    }
    if (len >= sizeof(card->output) - card->output_len) {
        keep = (uint32_t)sizeof(card->output) / 2;
        if (keep > card->output_len) keep = card->output_len;
        memmove(card->output, card->output + card->output_len - keep, keep);
        card->output_len = keep;
    }
    memcpy(card->output + card->output_len, data, len);
    card->output_len += len;
    card->output[card->output_len] = '\0';
}

void ma_tui_tool_end(ma_tui *ui, uint8_t index, int32_t code)
{
    if (index >= MA_MAX_TOOL_CALLS) return;
    ui->tools[index].state = code < 0 ? 3 : 2;
    ui->tools[index].code = code;
}

void ma_tui_tool_clear(ma_tui *ui)
{
    memset(ui->tools, 0, sizeof(ui->tools));
    ui->tool_card_count = 0;
}

static void erase_codepoint(ma_tui *ui)
{
    if (!ui->input_len) return;
    do ui->input_len--;
    while (ui->input_len &&
           ((uint8_t)ui->input[ui->input_len] & 0xc0u) == 0x80u);
    ui->input[ui->input_len] = '\0';
}

ma_tui_input ma_tui_input_byte(ma_tui *ui, uint8_t c)
{
    if (c == 3u) return ui->busy ? MA_TUI_INPUT_CANCEL : MA_TUI_INPUT_EXIT;
    if (c == 0x1bu) return MA_TUI_INPUT_CANCEL;
    if (c == '\n' || c == '\r') return MA_TUI_INPUT_SUBMIT;
    if (c == 0x7fu || c == 0x08u) {
        erase_codepoint(ui);
        return MA_TUI_INPUT_NONE;
    }
    if ((c >= 0x20u || c >= 0x80u) && ui->input_len + 1 < sizeof(ui->input)) {
        ui->input[ui->input_len++] = (char)c;
        ui->input[ui->input_len] = '\0';
    }
    return MA_TUI_INPUT_NONE;
}

ma_status ma_tui_read_line(ma_tui *ui, char **out, uint32_t *len)
{
    (void)ui;
    (void)out;
    (void)len;
    return MA_ERR_STATE;
}
