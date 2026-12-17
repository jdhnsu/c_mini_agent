/*
 * ma_serial_ui.h - streaming ANSI serial chat UI and REPL input for ESP32.
 */
#ifndef MA_SERIAL_UI_H
#define MA_SERIAL_UI_H

#include "mini_agent.h"
#include "ma_config.h"
#include "ma_http_esp32.h"
#include "ma_wifi_esp32.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool    ansi;
    uint8_t assistant_open;
    uint8_t thought_open;
    int64_t turn_start_us;
    int64_t first_token_us;
    uint32_t bytes_printed;
} ma_serial_ui;

/* Configure stdio buffering and initialize UI state. */
void ma_serial_ui_init(ma_serial_ui *ui, bool ansi);

/* Clear screen (ANSI) and print startup/status banner. */
void ma_serial_ui_clear(ma_serial_ui *ui);
void ma_serial_ui_banner(ma_serial_ui *ui, const ma_profile *profile,
                         const ma_wifi_esp32_info *wifi);
void ma_serial_ui_help(ma_serial_ui *ui);

/* Status / error helpers. */
void ma_serial_ui_info(ma_serial_ui *ui, const char *msg);
void ma_serial_ui_error(ma_serial_ui *ui, const char *msg);

/* Reset per-turn streaming flags before starting a request. */
void ma_serial_ui_begin_turn(ma_serial_ui *ui);

/* Callback suitable for ma_http_esp32_run(). */
int  ma_serial_ui_event_cb(void *user, const ma_event *event);

/* Print turn completion metrics (tokens, latency, heap). */
void ma_serial_ui_turn_summary(ma_serial_ui *ui, const ma_agent *agent,
                               const ma_http_esp32_result *res, ma_status st);

/*
 * Blocking interactive UTF-8 line reader over UART/USB-Serial-JTAG stdio.
 * Returns number of bytes read (excluding NUL), 0 on empty line.
 */
uint32_t ma_serial_ui_read_line(ma_serial_ui *ui, const char *prompt,
                                char *buf, uint32_t cap);

#ifdef __cplusplus
}
#endif
#endif
