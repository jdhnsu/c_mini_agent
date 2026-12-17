/* Linux terminal chat client for the Mini Agent provider stack. */
#include "mini_agent.h"
#include "ma_config_host.h"
#include "ma_http_linux.h"
#include "ma_prov.h"
#include "ma_tui.h"
#include "ma_tools_linux.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <locale.h>

#define PROFILE_CAP 16

typedef struct {
    ma_agent agent;
    ma_http_linux http;
    ma_pstream provider_stream;
    ma_profile *profile;
    ma_linux_tools linux_tools;
    ma_msg slots[24];
    uint8_t text[16384];
    uint8_t request[2048];
    uint8_t line[2048];
    uint8_t draft[8192];
    uint8_t toolout[MA_BASH_OUTPUT_MAX];
    ma_event events[64];
} tui_session;

typedef struct {
    ma_tui *ui;
    tui_session *session;
} event_context;

static event_context tui_event_context;
static ma_http_result tui_http_result;
static char pending_input[MA_TUI_INPUT_CAP];
static uint8_t pending_ready;
static int handle_event(void *user, const ma_event *event);

static ma_status start_request(ma_tui *ui, tui_session *session,
                               const uint8_t *text, uint32_t len)
{
    ma_status st = ma_agent_user(&session->agent, text, len);
    if (st != MA_OK) return st;
    ui->busy = 1;
    tui_event_context.ui = ui;
    tui_event_context.session = session;
    memset(&tui_http_result, 0, sizeof(tui_http_result));
    st = ma_http_linux_start(&session->http, &session->agent,
                             session->profile, handle_event,
                             &tui_event_context, &tui_http_result);
    if (st != MA_AGAIN) {
        ui->busy = 0;
        ma_agent_reset(&session->agent);
    }
    return st;
}

static ma_status init_agent(tui_session *session, ma_profile *profile)
{
    ma_agent_cfg cfg;
    if (!profile) return MA_ERR_INVAL;
    if (!profile->model[0] || !profile->base_url[0]) return MA_ERR_INVAL;
    if (!ma_profile_resolve_key(profile)) return MA_ERR_INVAL;
    memset(&cfg, 0, sizeof(cfg));
    cfg.msg_slots = session->slots;
    cfg.max_msgs = 24;
    cfg.text_buf = session->text;
    cfg.text_cap = sizeof(session->text);
    cfg.model = profile->model;
    cfg.system_prompt =
        (const uint8_t *)"Use local tools when useful. "
        "Prefer read_file/list_dir/search_text for inspection. "
        "Use bash for commands and file writes. "
        "Always state intent in the bash command; inspect output before further steps.";
    cfg.system_len =
        (uint32_t)strlen((const char *)cfg.system_prompt);
    cfg.tools = session->linux_tools.defs;
    cfg.tool_count = 4;
    cfg.tool_out = session->toolout;
    cfg.tool_out_cap = sizeof(session->toolout);
    cfg.draft_buf = session->draft;
    cfg.draft_cap = sizeof(session->draft);
    cfg.req_buf = session->request;
    cfg.req_cap = sizeof(session->request);
    cfg.line_buf = session->line;
    cfg.line_cap = sizeof(session->line);
    cfg.events = session->events;
    cfg.event_cap = 64;
    cfg.protocol = (uint8_t)profile->protocol;
    cfg.prov = &session->provider_stream;
    cfg.max_tokens = profile->max_tokens;
    session->profile = profile;
    return ma_agent_init(&session->agent, &cfg);
}

static void append_codepoint(ma_tui *ui, uint32_t cp)
{
    uint8_t out[4];
    uint32_t n = 0;
    if (cp <= 0x7fu) out[n++] = (uint8_t)cp;
    else if (cp <= 0x7ffu) {
        out[n++] = (uint8_t)(0xc0u | (cp >> 6));
        out[n++] = (uint8_t)(0x80u | (cp & 0x3fu));
    } else if (cp <= 0xffffu) {
        out[n++] = (uint8_t)(0xe0u | (cp >> 12));
        out[n++] = (uint8_t)(0x80u | ((cp >> 6) & 0x3fu));
        out[n++] = (uint8_t)(0x80u | (cp & 0x3fu));
    } else {
        out[n++] = (uint8_t)(0xf0u | (cp >> 18));
        out[n++] = (uint8_t)(0x80u | ((cp >> 12) & 0x3fu));
        out[n++] = (uint8_t)(0x80u | ((cp >> 6) & 0x3fu));
        out[n++] = (uint8_t)(0x80u | (cp & 0x3fu));
    }
    if (ui->input_len + n < sizeof(ui->input)) {
        memcpy(ui->input + ui->input_len, out, n);
        ui->input_len += n;
        ui->input[ui->input_len] = '\0';
    }
}

static int handle_event(void *user, const ma_event *event)
{
    event_context *ctx = (event_context *)user;
    if (event->kind == MA_EV_DELTA) {
        ma_tui_begin_assistant(ctx->ui);
        ma_tui_append_bytes(ctx->ui, event->data, event->len);
    } else if (event->kind == MA_EV_THOUGHT) {
        ma_tui_thought(ctx->ui, event->data, event->len);
    } else if (event->kind == MA_EV_TOOL_BEGIN) {
        ma_tui_tool_begin(ctx->ui, event->tool_idx, event->data, event->len);
    } else if (event->kind == MA_EV_TOOL_PROGRESS) {
        ma_tui_tool_progress(ctx->ui, event->tool_idx, event->data, event->len);
    } else if (event->kind == MA_EV_TOOL_END) {
        ma_tui_tool_end(ctx->ui, event->tool_idx, event->code);
    } else if (event->kind == MA_EV_DONE) {
        ma_tui_end_assistant(ctx->ui);
    } else if (event->kind == MA_EV_ERROR) {
        ma_tui_message(ctx->ui, "Error",
                       ma_status_str((ma_status)event->code));
    }
    return ma_tui_render(ctx->ui) == MA_OK ? 0 : 1;
}

static const char *skip_space(const char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    return s;
}

static void show_profiles(ma_tui *ui, ma_profile *profiles, int count)
{
    char line[128];
    int i;
    ma_tui_append(ui, "Profiles:\n");
    for (i = 0; i < count; i++) {
        (void)snprintf(line, sizeof(line), "  %.*s%s  model=%.*s\n",
                       MA_CFG_NAME_MAX - 1, profiles[i].name,
                       &profiles[i] == ui->profile ? " *" : "",
                       MA_CFG_MODEL_MAX - 1, profiles[i].model);
        ma_tui_append(ui, line);
    }
}

static ma_status switch_profile(ma_tui *ui, tui_session *session,
                                ma_profile *profiles, int count,
                                const char *name)
{
    ma_profile *profile = ma_config_find(profiles, (uint32_t)count, name);
    char message[128];
    ma_status st;
    if (!profile) {
        ma_tui_message(ui, "System", "profile not found");
        return MA_ERR_INVAL;
    }
    st = init_agent(session, profile);
    if (st != MA_OK) {
        ma_tui_message(ui, "Error", st == MA_ERR_INVAL ?
            "missing API key/model for profile" : ma_status_str(st));
        return st;
    }
    ma_tui_set_profile(ui, profile);
    (void)snprintf(message, sizeof(message), "switched to %s (%s)",
                   profile->name, profile->model);
    ma_tui_message(ui, "System", message);
    return MA_OK;
}

int main(int argc, char **argv)
{
    ma_profile profiles[PROFILE_CAP];
    ma_tui_terminal terminal;
    ma_tui ui;
    static tui_session session;
    const char *config_path = getenv("MA_CONFIG");
    const char *profile_name = argc > 1 ? argv[1] : getenv("MA_PROFILE");
    uint32_t err_line = 0;
    int count;
    ma_status st;

    (void)setlocale(LC_CTYPE, "");
    memset(&session, 0, sizeof(session));
    if (ma_linux_tools_init(&session.linux_tools) != 4) return 1;
    if (!config_path) config_path = ma_config_default_path();
    if (!config_path) {
        fprintf(stderr, "config not found; set MA_CONFIG or create mini_agent.ini\n");
        return 2;
    }
    count = ma_config_load_file(config_path, profiles, PROFILE_CAP, &err_line);
    if (count < 0) {
        fprintf(stderr, "cannot load %s (line %u)\n", config_path, err_line);
        return 2;
    }
    if (!count) {
        fprintf(stderr, "no profiles in %s\n", config_path);
        return 2;
    }
    st = init_agent(&session,
                    ma_config_find(profiles, (uint32_t)count, profile_name));
    if (st != MA_OK) {
        fprintf(stderr, "cannot initialize profile: %s\n", ma_status_str(st));
        return 2;
    }
    st = ma_http_linux_init(&session.http);
    if (st != MA_OK) {
        fprintf(stderr, "HTTP init failed: %s\n", ma_status_str(st));
        return 1;
    }
    st = ma_tui_terminal_open(&terminal);
    if (st != MA_OK) {
        ma_http_linux_close(&session.http);
        fprintf(stderr, "interactive TTY required: %s\n", ma_status_str(st));
        return 2;
    }
    ma_tui_init(&ui, &terminal);
    ma_tui_set_profile(&ui, session.profile);
    ma_tui_message(&ui, "System",
                   "Mini Agent ready. Type /help for commands.");
    (void)ma_tui_render(&ui);

    for (;;) {
        char submitted[MA_TUI_INPUT_CAP];
        uint32_t input_len = 0;
        ma_tui_event event;
        ma_tui_input action = MA_TUI_INPUT_NONE;
        st = ma_tui_terminal_event(&terminal, &event, 25);
        if (st != MA_OK) break;

        ui.busy = ma_http_linux_active(&session.http) ||
                   ma_agent_get_state(&session.agent) != MA_STATE_IDLE;
        if (ma_http_linux_active(&session.http)) {
            st = ma_http_linux_poll(&session.http, 10);
            if (st == MA_OK) {
                ui.busy = 0;
                ma_http_linux_cancel(&session.http);
                if (pending_ready) {
                    uint32_t pending_len =
                        (uint32_t)strlen(pending_input);
                    pending_ready = 0;
                    ma_tui_tool_clear(&ui);
                    ma_tui_message(&ui, "You", pending_input);
                    st = start_request(&ui, &session,
                        (const uint8_t *)pending_input, pending_len);
                    if (st != MA_AGAIN)
                        ma_tui_message(&ui, "Error", ma_status_str(st));
                }
                (void)ma_tui_render(&ui);
            } else if (st != MA_AGAIN) {
                char detail[384];
                (void)snprintf(detail, sizeof(detail), "%s%s%s",
                    ma_status_str(st),
                    tui_http_result.message[0] ? ": " : "",
                    tui_http_result.message);
                ma_tui_message(&ui, "Request error", detail);
                ui.busy = 0;
                pending_ready = 0;
                ma_http_linux_cancel(&session.http);
                ma_agent_reset(&session.agent);
                (void)ma_tui_render(&ui);
            }
        }
        if (event.type == MA_TUI_EV_NONE) continue;
        if (event.type == MA_TUI_EV_RESIZE) {
            (void)ma_tui_render(&ui);
            continue;
        }
        if (event.type == MA_TUI_EV_KEY) {
            if (event.key == MA_TUI_KEY_CTRL_C) {
                action = ui.busy ? MA_TUI_INPUT_CANCEL : MA_TUI_INPUT_EXIT;
            } else if (event.key == MA_TUI_KEY_ESC) {
                action = ui.busy ? MA_TUI_INPUT_CANCEL : MA_TUI_INPUT_NONE;
            } else if (event.key == MA_TUI_KEY_ENTER ||
                       event.key == MA_TUI_KEY_CTRL_J) {
                action = ((event.mod & MA_TUI_MOD_ALT) ||
                          event.key == MA_TUI_KEY_CTRL_J) ?
                    MA_TUI_INPUT_NEWLINE : MA_TUI_INPUT_SUBMIT;
            } else if (event.key == MA_TUI_KEY_BACKSPACE ||
                       event.key == MA_TUI_KEY_DELETE) {
                (void)ma_tui_input_byte(&ui, 0x7f);
            } else if (event.key == MA_TUI_KEY_UP && ui.history_count) {
                        if (ui.history_cursor == ui.history_count)
                            ui.history_cursor = ui.history_count - 1;
                        else if (ui.history_cursor) ui.history_cursor--;
                        (void)snprintf(ui.input, sizeof(ui.input), "%s",
                            ui.history[ui.history_cursor % MA_TUI_HISTORY_CAP]);
                        ui.input_len = (uint32_t)strlen(ui.input);
            } else if (event.key == MA_TUI_KEY_DOWN) {
                        if (ui.history_cursor + 1 < ui.history_count) {
                            ui.history_cursor++;
                            (void)snprintf(ui.input, sizeof(ui.input), "%s",
                                ui.history[ui.history_cursor % MA_TUI_HISTORY_CAP]);
                            ui.input_len = (uint32_t)strlen(ui.input);
                        } else {
                            ui.history_cursor = ui.history_count;
                            ui.input_len = 0;
                            ui.input[0] = '\0';
                        }
            } else if (event.key == MA_TUI_KEY_PAGE_UP) {
                ma_tui_scroll(&ui, 5);
            } else if (event.key == MA_TUI_KEY_PAGE_DOWN) {
                ma_tui_scroll(&ui, -5);
            } else if (event.key == MA_TUI_KEY_END) {
                ma_tui_jump_latest(&ui);
            } else if (event.key == MA_TUI_KEY_TAB) {
                static const char *commands[] = {
                    "/clear", "/help", "/profile ", "/profiles", "/quit"
                };
                uint32_t i;
                for (i = 0; i < sizeof(commands) / sizeof(commands[0]); i++) {
                    if (strncmp(ui.input, commands[i], ui.input_len) == 0) {
                        (void)snprintf(ui.input, sizeof(ui.input), "%s", commands[i]);
                        ui.input_len = (uint32_t)strlen(ui.input);
                        break;
                    }
                }
            } else if (event.ch) {
                append_codepoint(&ui, event.ch);
            }
        }
        if (action == MA_TUI_INPUT_CANCEL) {
            if (ma_http_linux_active(&session.http)) {
                ma_http_linux_cancel(&session.http);
                ui.busy = 0;
                ma_agent_reset(&session.agent);
                pending_ready = 0;
                ma_tui_message(&ui, "System", "request cancelled");
                (void)ma_tui_render(&ui);
            }
            continue;
        }
        if (action == MA_TUI_INPUT_EXIT) break;
        if (action == MA_TUI_INPUT_NEWLINE) {
            if (ui.input_len + 1 < sizeof(ui.input)) {
                ui.input[ui.input_len++] = '\n';
                ui.input[ui.input_len] = '\0';
            }
            (void)ma_tui_render(&ui);
            continue;
        }
        if (action != MA_TUI_INPUT_SUBMIT) {
            (void)ma_tui_render(&ui);
            continue;
        }
        input_len = ui.input_len;
        if (input_len >= sizeof(submitted)) input_len = sizeof(submitted) - 1;
        memcpy(submitted, ui.input, input_len);
        submitted[input_len] = '\0';
        ui.input_len = 0;
        ui.input[0] = '\0';
        if (input_len == 0) {
            (void)ma_tui_render(&ui);
            continue;
        }

        if (submitted[0] == '/') {
            if (strcmp(submitted, "/quit") == 0) break;
            if (ui.busy &&
                (strcmp(submitted, "/clear") == 0 ||
                 strncmp(submitted, "/profile ", 9) == 0)) {
                ma_tui_message(&ui, "System",
                    "request is running; press Esc to cancel first");
                (void)ma_tui_render(&ui);
                continue;
            }
            if (strcmp(submitted, "/clear") == 0) {
                ma_agent_reset(&session.agent);
                ma_tui_clear(&ui);
                ma_tui_message(&ui, "System", "conversation cleared");
                (void)ma_tui_render(&ui);
                continue;
            }
            if (strcmp(submitted, "/profiles") == 0) {
                show_profiles(&ui, profiles, count);
                (void)ma_tui_render(&ui);
                continue;
            }
            if (strncmp(submitted, "/profile ", 9) == 0) {
                const char *name = skip_space(submitted + 9);
                if (*name) (void)switch_profile(
                    &ui, &session, profiles, count, name);
                else ma_tui_message(&ui, "System", "usage: /profile NAME");
                (void)ma_tui_render(&ui);
                continue;
            }
            if (strcmp(submitted, "/help") == 0) {
                ma_tui_message(&ui, "Help",
                    "/profiles, /profile NAME, /clear, /quit; Ctrl+C exits");
                (void)ma_tui_render(&ui);
                continue;
            }
            ma_tui_message(&ui, "System", "unknown command; type /help");
            (void)ma_tui_render(&ui);
            continue;
        }

        ma_tui_history_push(&ui, submitted);
        if (ui.busy || ma_http_linux_active(&session.http) ||
            ma_agent_get_state(&session.agent) != MA_STATE_IDLE) {
            if (pending_ready) {
                ma_tui_message(&ui, "System",
                    "a follow-up is already queued; Esc cancels current request");
            } else {
                (void)snprintf(pending_input, sizeof(pending_input), "%s", submitted);
                pending_ready = 1;
                ma_tui_message(&ui, "Queued", submitted);
            }
            ui.input_len = 0;
            ui.input[0] = '\0';
            (void)ma_tui_render(&ui);
            continue;
        }
        ma_tui_tool_clear(&ui);
        ma_tui_message(&ui, "You", submitted);
        st = start_request(&ui, &session, (const uint8_t *)submitted, input_len);
        if (st == MA_ERR_BUSY || st == MA_ERR_STATE) {
            (void)snprintf(pending_input, sizeof(pending_input), "%s", submitted);
            pending_ready = 1;
            ui.busy = 1;
            ma_tui_message(&ui, "Queued", submitted);
        } else if (st != MA_AGAIN) {
            ma_tui_message(&ui, "Error", ma_status_str(st));
            continue;
        }
        ui.input_len = 0;
        ui.input[0] = '\0';
        (void)ma_tui_render(&ui);
    }

    ma_tui_terminal_close(&terminal);
    ma_http_linux_close(&session.http);
    return 0;
}
