/* platform/esp32/ma_serial_ui.c - streaming ANSI serial chat UI & REPL. */
#include "ma_serial_ui.h"
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_idf_version.h"
#include "esp_system.h"
#include "esp_timer.h"
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define C_RESET  "\x1b[0m"
#define C_BOLD   "\x1b[1m"
#define C_DIM    "\x1b[2m"
#define C_RED    "\x1b[31m"
#define C_GREEN  "\x1b[32m"
#define C_YELLOW "\x1b[33m"
#define C_CYAN   "\x1b[36m"
#define C_BGREEN "\x1b[1;32m"
#define C_BCYAN  "\x1b[1;36m"
#define C_BYEL   "\x1b[1;33m"
#define C_BRED   "\x1b[1;31m"

static const char *sgr(const ma_serial_ui *ui, const char *code)
{
    return (ui && ui->ansi) ? code : "";
}

static void close_sections(ma_serial_ui *ui)
{
    if (ui->thought_open) {
        fputs(sgr(ui, C_RESET), stdout);
        putchar('\n');
        ui->thought_open = 0;
    }
    if (ui->assistant_open) {
        fputs(sgr(ui, C_RESET), stdout);
        putchar('\n');
        ui->assistant_open = 0;
    }
}

void ma_serial_ui_init(ma_serial_ui *ui, bool ansi)
{
    if (!ui) return;
    memset(ui, 0, sizeof(*ui));
    ui->ansi = ansi;
    setvbuf(stdin, NULL, _IONBF, 0);
    setvbuf(stdout, NULL, _IONBF, 0);
}

void ma_serial_ui_clear(ma_serial_ui *ui)
{
    if (ui && ui->ansi) {
        fputs("\x1b[2J\x1b[H", stdout);
        fflush(stdout);
    }
}

void ma_serial_ui_banner(ma_serial_ui *ui, const ma_profile *profile,
                         const ma_wifi_esp32_info *wifi)
{
    const char *dim = sgr(ui, C_DIM);
    const char *rst = sgr(ui, C_RESET);
    const char *cyan = sgr(ui, C_BCYAN);
    const char *grn = sgr(ui, C_GREEN);
    const char *red = sgr(ui, C_RED);

    printf("\n%s+--------------------------------------------------------------+%s\n",
           cyan, rst);
    printf("%s| c_mini_agent ESP32 Serial UI  (%s / %s)%s\n",
           cyan, CONFIG_IDF_TARGET, esp_get_idf_version(), rst);
    printf("%s+--------------------------------------------------------------+%s\n",
           cyan, rst);

    if (wifi && wifi->connected) {
        printf("  Wi-Fi  : %sconnected%s (%s @ %s, %d dBm)\n",
               grn, rst, wifi->ssid, wifi->ip, wifi->rssi);
    } else {
        printf("  Wi-Fi  : %sdisconnected%s %s(use /wifi <ssid> <pass>)%s\n",
               red, rst, dim, rst);
    }

    if (profile) {
        printf("  Profile: [%s]  Proto: %s  Model: %s\n",
               profile->name[0] ? profile->name : "default",
               ma_protocol_str(profile->protocol),
               profile->model[0] ? profile->model : "(unset)");
        printf("  URL    : %s%s%s\n",
               dim, profile->base_url[0] ? profile->base_url : "(unset)", rst);
        printf("  API Key: %s%s%s\n",
               profile->api_key[0] ? grn : red,
               profile->api_key[0] ? "configured" : "missing (use /key <api_key>)",
               rst);
    }
    printf("  %sHeap: %" PRIu32 " bytes free | Type /help for commands%s\n\n",
           dim, (uint32_t)esp_get_free_heap_size(), rst);
    fflush(stdout);
}

void ma_serial_ui_help(ma_serial_ui *ui)
{
    const char *cyan = sgr(ui, C_BCYAN);
    const char *dim = sgr(ui, C_DIM);
    const char *rst = sgr(ui, C_RESET);

    printf("\n%sCommands:%s\n", cyan, rst);
    printf("  /help                      Show this help\n");
    printf("  /info                      Show Wi-Fi, active profile, and heap status\n");
    printf("  /profiles                  List profiles parsed from embedded mini_agent.ini\n");
    printf("  /profile <name>            Switch active profile (saved to NVS)\n");
    printf("  /wifi <ssid> [password]    Connect Wi-Fi & save credentials to NVS\n");
    printf("  /key <api_key>             Set API key override (saved to NVS)\n");
    printf("  /model <model_name>        Set model override (saved to NVS)\n");
    printf("  /url <base_url>            Set base_url override (saved to NVS)\n");
    printf("  /proto <openai|anthropic|gemini>  Set wire protocol (saved to NVS)\n");
    printf("  /reset                     Clear conversation history\n");
    printf("  /clear                     Clear terminal screen\n");
    printf("  %sAny other line sends a prompt to the AI agent.%s\n\n", dim, rst);
    fflush(stdout);
}

void ma_serial_ui_info(ma_serial_ui *ui, const char *msg)
{
    printf("%s[info]%s %s\n", sgr(ui, C_CYAN), sgr(ui, C_RESET), msg ? msg : "");
    fflush(stdout);
}

void ma_serial_ui_error(ma_serial_ui *ui, const char *msg)
{
    printf("%s[error]%s %s\n", sgr(ui, C_BRED), sgr(ui, C_RESET), msg ? msg : "");
    fflush(stdout);
}

void ma_serial_ui_begin_turn(ma_serial_ui *ui)
{
    if (!ui) return;
    ui->assistant_open = 0;
    ui->thought_open = 0;
    ui->turn_start_us = esp_timer_get_time();
    ui->first_token_us = 0;
    ui->bytes_printed = 0;
}

int ma_serial_ui_event_cb(void *user, const ma_event *event)
{
    ma_serial_ui *ui = (ma_serial_ui *)user;
    if (!ui || !event) return 0;

    switch (event->kind) {
    case MA_EV_THOUGHT:
        if (ui->assistant_open) break;
        if (!ui->thought_open) {
            printf("\n%s[Thinking]%s\n%s",
                   sgr(ui, C_DIM), sgr(ui, C_RESET), sgr(ui, C_DIM));
            ui->thought_open = 1;
        }
        if (event->len > 0) {
            fwrite(event->data, 1, event->len, stdout);
        }
        fflush(stdout);
        break;

    case MA_EV_DELTA:
        if (ui->thought_open) {
            fputs(sgr(ui, C_RESET), stdout);
            putchar('\n');
            ui->thought_open = 0;
        }
        if (!ui->assistant_open) {
            if (ui->first_token_us == 0) {
                ui->first_token_us = esp_timer_get_time();
            }
            printf("\n%sAssistant%s\n", sgr(ui, C_BCYAN), sgr(ui, C_RESET));
            ui->assistant_open = 1;
        }
        if (event->len > 0) {
            fwrite(event->data, 1, event->len, stdout);
            ui->bytes_printed += event->len;
        }
        fflush(stdout);
        break;

    case MA_EV_TOOL_BEGIN:
        close_sections(ui);
        printf("\n%s[Tool: %.*s]%s %srunning...%s ",
               sgr(ui, C_BYEL), (int)event->len, (const char *)event->data,
               sgr(ui, C_RESET), sgr(ui, C_DIM), sgr(ui, C_RESET));
        fflush(stdout);
        break;

    case MA_EV_TOOL_PROGRESS:
        if (event->len > 0) {
            printf("%s%.*s%s", sgr(ui, C_DIM),
                   (int)event->len, (const char *)event->data,
                   sgr(ui, C_RESET));
            fflush(stdout);
        }
        break;

    case MA_EV_TOOL_END:
        if (event->code >= 0) {
            printf("%sOK (%" PRId32 " B)%s\n",
                   sgr(ui, C_GREEN), event->code, sgr(ui, C_RESET));
        } else {
            printf("%sFAILED (%s)%s\n",
                   sgr(ui, C_RED),
                   ma_status_str((ma_status)(-event->code)),
                   sgr(ui, C_RESET));
        }
        fflush(stdout);
        break;

    case MA_EV_DONE:
        close_sections(ui);
        fflush(stdout);
        break;

    case MA_EV_ERROR:
        close_sections(ui);
        printf("\n%s[Agent Error]%s %s\n",
               sgr(ui, C_BRED), sgr(ui, C_RESET),
               ma_status_str((ma_status)event->code));
        fflush(stdout);
        break;

    default:
        break;
    }
    return 0;
}

void ma_serial_ui_turn_summary(ma_serial_ui *ui, const ma_agent *agent,
                               const ma_http_esp32_result *res, ma_status st)
{
    int64_t now_us = esp_timer_get_time();
    uint32_t total_ms = (ui && now_us > ui->turn_start_us)
                            ? (uint32_t)((now_us - ui->turn_start_us) / 1000)
                            : 0;
    const char *dim = sgr(ui, C_DIM);
    const char *rst = sgr(ui, C_RESET);

    close_sections(ui);
    if (st == MA_OK) {
        printf("\n%s--- done | reqs=%u | tokens(in/out)=%lld/%lld | %ums | heap=%" PRIu32 "B ---%s\n\n",
               dim,
               res ? (unsigned)res->requests : 0u,
               agent ? (long long)agent->prompt_tokens : 0LL,
               agent ? (long long)agent->completion_tokens : 0LL,
               (unsigned)total_ms,
               (uint32_t)esp_get_free_heap_size(),
               rst);
    } else {
        printf("\n%s[Request Failed]%s %s (http=%d, esp=%s",
               sgr(ui, C_BRED), rst, ma_status_str(st),
               res ? res->http_code : 0,
               res ? esp_err_to_name((esp_err_t)res->esp_err) : "none");
        if (res && res->tls_err != 0) {
            printf(", tls=-0x%x, flags=0x%x", -res->tls_err, res->tls_flags);
        }
        putchar(')');
        if (res && res->message[0]) {
            printf(": %s", res->message);
        }
        printf("\n\n");
    }
    fflush(stdout);
}

static void erase_last_utf8_char(ma_serial_ui *ui, const char *prompt,
                                 char *buf, uint32_t *len)
{
    uint32_t n = *len;
    bool multibyte = false;
    if (n == 0) return;

    if (((uint8_t)buf[n - 1] & 0x80u) != 0) multibyte = true;
    while (n > 0 && (((uint8_t)buf[n - 1] & 0xC0u) == 0x80u)) {
        n--;
    }
    if (n > 0) n--;
    buf[n] = '\0';
    *len = n;

    if (!multibyte) {
        fputs("\b \b", stdout);
    } else if (ui && ui->ansi) {
        printf("\r%s%s\x1b[K", prompt, buf);
    } else {
        fputs("\b \b", stdout);
    }
    fflush(stdout);
}

uint32_t ma_serial_ui_read_line(ma_serial_ui *ui, const char *prompt,
                                char *buf, uint32_t cap)
{
    uint32_t len = 0;
    bool prev_cr = false;
    int esc_state = 0; /* 0=normal, 1=got ESC, 2=CSI '[' */

    if (!buf || cap == 0) return 0;
    buf[0] = '\0';

    printf("%s%s%s", sgr(ui, C_BGREEN), prompt ? prompt : "> ", sgr(ui, C_RESET));
    fflush(stdout);

    for (;;) {
        uint8_t ch = 0;
        ssize_t r = read(STDIN_FILENO, &ch, 1);
        if (r <= 0) {
            if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                clearerr(stdin);
            }
            vTaskDelay(pdMS_TO_TICKS(15));
            continue;
        }

        if (esc_state == 1) {
            if (ch == '[') { esc_state = 2; continue; }
            esc_state = 0;
            continue;
        }
        if (esc_state == 2) {
            if (ch >= 0x40 && ch <= 0x7e) esc_state = 0;
            continue;
        }
        if (ch == 0x1b) {
            esc_state = 1;
            continue;
        }

        if (ch == '\n' && prev_cr) {
            prev_cr = false;
            continue;
        }
        prev_cr = false;

        if (ch == '\r' || ch == '\n') {
            prev_cr = (ch == '\r');
            putchar('\n');
            fflush(stdout);
            buf[len] = '\0';
            return len;
        }

        if (ch == 0x03 || ch == 0x15) { /* Ctrl+C or Ctrl+U: clear line */
            len = 0;
            buf[0] = '\0';
            if (ui && ui->ansi) {
                printf("\r%s%s%s\x1b[K",
                       sgr(ui, C_BGREEN), prompt ? prompt : "> ",
                       sgr(ui, C_RESET));
            } else {
                printf("^C\n%s", prompt ? prompt : "> ");
            }
            fflush(stdout);
            continue;
        }

        if (ch == 0x08 || ch == 0x7f) { /* Backspace / DEL */
            char clean_prompt[64];
            if (ui && ui->ansi) {
                snprintf(clean_prompt, sizeof(clean_prompt), "%s%s%s",
                         C_BGREEN, prompt ? prompt : "> ", C_RESET);
            } else {
                snprintf(clean_prompt, sizeof(clean_prompt), "%s",
                         prompt ? prompt : "> ");
            }
            erase_last_utf8_char(ui, clean_prompt, buf, &len);
            continue;
        }

        if (ch < 0x20) continue;

        if (len + 1 < cap) {
            buf[len++] = (char)ch;
            buf[len] = '\0';
            putchar((int)ch);
            fflush(stdout);
        }
    }
}
