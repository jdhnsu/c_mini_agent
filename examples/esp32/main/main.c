/*
 * main.c - c_mini_agent interactive ESP32 serial UI & HTTPS client demo.
 */
#include "mini_agent.h"
#include "ma_config.h"
#include "ma_prov.h"
#include "ma_http_esp32.h"
#include "ma_wifi_esp32.h"
#include "ma_tools_esp32.h"
#include "ma_serial_ui.h"

#include "sdkconfig.h"
#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

#include <stdio.h>
#include <string.h>

#define MA_NVS_NS       "mini_agent"
#define MA_PROFILE_CAP  16
#define MA_INPUT_CAP    1024

extern const char _binary_mini_agent_ini_start[];
extern const char _binary_mini_agent_ini_end[];

static ma_msg       s_slots[16];
static uint8_t      s_text_buf[8192];
static uint8_t      s_req_buf[1024];
static uint8_t      s_line_buf[2048];
static uint8_t      s_draft_buf[4096];
static uint8_t      s_tool_out[512];
static ma_event     s_events[32];
static ma_pstream   s_pstream;
static ma_agent     s_agent;
static ma_http_esp32 s_http;
static ma_serial_ui s_ui;

static ma_profile   s_profiles[MA_PROFILE_CAP];
static int          s_profile_count;
static ma_profile   s_active_profile;
static char         s_wifi_ssid[33];
static char         s_wifi_pass[65];

static const char s_system_prompt[] =
    "You are c_mini_agent running on an ESP32 microcontroller. "
    "Keep replies concise and clear for serial terminal display. "
    "Use available device tools (get_device_info, get_uptime) when asked about hardware or status.";

static void nvs_read_str_opt(nvs_handle_t h, const char *key,
                             char *out, size_t cap)
{
    size_t len = cap;
    if (nvs_get_str(h, key, out, &len) != ESP_OK) {
        /* keep existing value on miss */
    }
}

static void nvs_save_str(const char *key, const char *val)
{
    nvs_handle_t h;
    if (nvs_open(MA_NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    if (val && val[0]) {
        nvs_set_str(h, key, val);
    } else {
        nvs_erase_key(h, key);
    }
    nvs_commit(h);
    nvs_close(h);
}

static void init_nvs(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

static void load_embedded_profiles(void)
{
    uint32_t ini_len = (uint32_t)(_binary_mini_agent_ini_end - _binary_mini_agent_ini_start);
    uint32_t err_line = 0;

    while (ini_len > 0 && _binary_mini_agent_ini_start[ini_len - 1] == '\0') {
        ini_len--;
    }
    s_profile_count = ma_config_parse(s_profiles, MA_PROFILE_CAP,
                                      _binary_mini_agent_ini_start,
                                      ini_len, &err_line);
    if (s_profile_count < 0) {
        s_profile_count = 0;
    }
}

static void select_profile(const char *name, bool apply_overrides)
{
    ma_profile *found = NULL;
    nvs_handle_t h;

    if (s_profile_count > 0) {
        found = ma_config_find(s_profiles, (uint32_t)s_profile_count,
                               (name && name[0]) ? name : NULL);
        if (!found) found = &s_profiles[0];
    }

    if (found) {
        s_active_profile = *found;
    } else {
        memset(&s_active_profile, 0, sizeof(s_active_profile));
        snprintf(s_active_profile.name, sizeof(s_active_profile.name), "%s",
                 (name && name[0]) ? name : "default");
        s_active_profile.protocol = MA_PROTO_OPENAI;
        s_active_profile.max_tokens = 1024;
    }

    if (apply_overrides) {
        if (CONFIG_MA_API_KEY_OVERRIDE[0]) {
            snprintf(s_active_profile.api_key, sizeof(s_active_profile.api_key),
                     "%s", CONFIG_MA_API_KEY_OVERRIDE);
        }
        if (CONFIG_MA_BASE_URL_OVERRIDE[0]) {
            snprintf(s_active_profile.base_url, sizeof(s_active_profile.base_url),
                     "%s", CONFIG_MA_BASE_URL_OVERRIDE);
        }
        if (CONFIG_MA_MODEL_OVERRIDE[0]) {
            snprintf(s_active_profile.model, sizeof(s_active_profile.model),
                     "%s", CONFIG_MA_MODEL_OVERRIDE);
        }

        if (nvs_open(MA_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
            char proto_buf[MA_CFG_PROTO_MAX] = {0};
            nvs_read_str_opt(h, "api_key", s_active_profile.api_key,
                             sizeof(s_active_profile.api_key));
            nvs_read_str_opt(h, "base_url", s_active_profile.base_url,
                             sizeof(s_active_profile.base_url));
            nvs_read_str_opt(h, "model", s_active_profile.model,
                             sizeof(s_active_profile.model));
            nvs_read_str_opt(h, "protocol", proto_buf, sizeof(proto_buf));
            if (proto_buf[0]) {
                int pr = ma_protocol_from_str(proto_buf);
                if (pr >= 0) {
                    s_active_profile.protocol = (ma_protocol)pr;
                    s_active_profile.path[0] = '\0';
                    s_active_profile.auth_header[0] = '\0';
                    s_active_profile.auth_prefix[0] = '\0';
                }
            }
            nvs_close(h);
        }
    }

    ma_profile_defaults(&s_active_profile);
}

static ma_status configure_agent(void)
{
    ma_agent_cfg cfg;
    uint32_t tool_count = 0;
    const ma_tool_def *tools = ma_tools_esp32_defs(&tool_count);

    memset(&cfg, 0, sizeof(cfg));
    cfg.msg_slots = s_slots;
    cfg.max_msgs = (uint32_t)(sizeof(s_slots) / sizeof(s_slots[0]));
    cfg.text_buf = s_text_buf;
    cfg.text_cap = sizeof(s_text_buf);
    cfg.system_prompt = (const uint8_t *)s_system_prompt;
    cfg.system_len = (uint32_t)(sizeof(s_system_prompt) - 1);
    cfg.model = s_active_profile.model[0] ? s_active_profile.model : "gpt-4o-mini";
    cfg.tools = tools;
    cfg.tool_count = tool_count;
    cfg.tool_out = s_tool_out;
    cfg.tool_out_cap = sizeof(s_tool_out);
    cfg.draft_buf = s_draft_buf;
    cfg.draft_cap = sizeof(s_draft_buf);
    cfg.req_buf = s_req_buf;
    cfg.req_cap = sizeof(s_req_buf);
    cfg.line_buf = s_line_buf;
    cfg.line_cap = sizeof(s_line_buf);
    cfg.events = s_events;
    cfg.event_cap = (uint32_t)(sizeof(s_events) / sizeof(s_events[0]));
    cfg.protocol = (uint8_t)s_active_profile.protocol;
    cfg.prov = &s_pstream;
    cfg.max_tokens = s_active_profile.max_tokens > 0
                         ? s_active_profile.max_tokens
                         : 1024;
    return ma_agent_init(&s_agent, &cfg);
}

static const char *skip_ws(const char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    return s;
}

static void list_profiles(void)
{
    int i;
    printf("\nProfiles (%d):\n", s_profile_count);
    for (i = 0; i < s_profile_count; i++) {
        const char *mark =
            (strcmp(s_profiles[i].name, s_active_profile.name) == 0) ? "*" : " ";
        printf("  %s %-12s proto=%-9s model=%s\n",
               mark, s_profiles[i].name,
               ma_protocol_str(s_profiles[i].protocol),
               s_profiles[i].model);
    }
    putchar('\n');
    fflush(stdout);
}

static void handle_command(const char *line)
{
    ma_wifi_esp32_info wifi;

    if (strcmp(line, "/help") == 0) {
        ma_serial_ui_help(&s_ui);
        return;
    }
    if (strcmp(line, "/clear") == 0) {
        ma_serial_ui_clear(&s_ui);
        ma_wifi_esp32_get_info(&wifi);
        ma_serial_ui_banner(&s_ui, &s_active_profile, &wifi);
        return;
    }
    if (strcmp(line, "/info") == 0) {
        ma_wifi_esp32_get_info(&wifi);
        ma_serial_ui_banner(&s_ui, &s_active_profile, &wifi);
        return;
    }
    if (strcmp(line, "/profiles") == 0) {
        list_profiles();
        return;
    }
    if (strcmp(line, "/reset") == 0) {
        configure_agent();
        ma_serial_ui_info(&s_ui, "Conversation history cleared.");
        return;
    }
    if (strncmp(line, "/profile", 8) == 0 && (line[8] == ' ' || line[8] == '\0')) {
        const char *arg = skip_ws(line + 8);
        if (!*arg) {
            list_profiles();
            return;
        }
        if (!ma_config_find(s_profiles, (uint32_t)s_profile_count, arg)) {
            ma_serial_ui_error(&s_ui, "Unknown profile name. Use /profiles to list.");
            return;
        }
        nvs_save_str("profile", arg);
        nvs_save_str("model", "");
        nvs_save_str("base_url", "");
        nvs_save_str("protocol", "");
        select_profile(arg, true);
        configure_agent();
        ma_serial_ui_info(&s_ui, "Switched profile.");
        return;
    }
    if (strncmp(line, "/key ", 5) == 0) {
        const char *arg = skip_ws(line + 5);
        if (!*arg) {
            ma_serial_ui_error(&s_ui, "Usage: /key <api_key>");
            return;
        }
        snprintf(s_active_profile.api_key, sizeof(s_active_profile.api_key),
                 "%s", arg);
        nvs_save_str("api_key", arg);
        ma_serial_ui_info(&s_ui, "API key updated and saved to NVS.");
        return;
    }
    if (strncmp(line, "/model ", 7) == 0) {
        const char *arg = skip_ws(line + 7);
        if (!*arg) {
            ma_serial_ui_error(&s_ui, "Usage: /model <model_name>");
            return;
        }
        snprintf(s_active_profile.model, sizeof(s_active_profile.model),
                 "%s", arg);
        nvs_save_str("model", arg);
        configure_agent();
        ma_serial_ui_info(&s_ui, "Model updated and saved to NVS.");
        return;
    }
    if (strncmp(line, "/url ", 5) == 0) {
        const char *arg = skip_ws(line + 5);
        size_t l;
        if (!*arg) {
            ma_serial_ui_error(&s_ui, "Usage: /url <base_url>");
            return;
        }
        snprintf(s_active_profile.base_url, sizeof(s_active_profile.base_url),
                 "%s", arg);
        l = strlen(s_active_profile.base_url);
        while (l > 0 && s_active_profile.base_url[l - 1] == '/') {
            s_active_profile.base_url[--l] = '\0';
        }
        nvs_save_str("base_url", s_active_profile.base_url);
        ma_serial_ui_info(&s_ui, "Base URL updated and saved to NVS.");
        return;
    }
    if (strncmp(line, "/proto ", 7) == 0) {
        const char *arg = skip_ws(line + 7);
        int pr = ma_protocol_from_str(arg);
        if (pr < 0) {
            ma_serial_ui_error(&s_ui, "Usage: /proto <openai|anthropic|gemini>");
            return;
        }
        s_active_profile.protocol = (ma_protocol)pr;
        s_active_profile.path[0] = '\0';
        s_active_profile.auth_header[0] = '\0';
        s_active_profile.auth_prefix[0] = '\0';
        ma_profile_defaults(&s_active_profile);
        nvs_save_str("protocol", arg);
        configure_agent();
        ma_serial_ui_info(&s_ui, "Protocol updated and saved to NVS.");
        return;
    }
    if (strncmp(line, "/wifi ", 6) == 0) {
        const char *p = skip_ws(line + 6);
        const char *sp;
        size_t slen;
        if (!*p) {
            ma_serial_ui_error(&s_ui, "Usage: /wifi <ssid> [password]");
            return;
        }
        sp = strchr(p, ' ');
        if (sp) {
            slen = (size_t)(sp - p);
            if (slen >= sizeof(s_wifi_ssid)) slen = sizeof(s_wifi_ssid) - 1;
            memcpy(s_wifi_ssid, p, slen);
            s_wifi_ssid[slen] = '\0';
            snprintf(s_wifi_pass, sizeof(s_wifi_pass), "%s", skip_ws(sp + 1));
        } else {
            snprintf(s_wifi_ssid, sizeof(s_wifi_ssid), "%s", p);
            s_wifi_pass[0] = '\0';
        }
        nvs_save_str("wifi_ssid", s_wifi_ssid);
        nvs_save_str("wifi_pass", s_wifi_pass);
        ma_serial_ui_info(&s_ui, "Connecting to Wi-Fi...");
        if (ma_wifi_esp32_connect(s_wifi_ssid, s_wifi_pass, 15000) == MA_OK) {
            ma_wifi_esp32_get_info(&wifi);
            ma_serial_ui_banner(&s_ui, &s_active_profile, &wifi);
        } else {
            ma_serial_ui_error(&s_ui, "Wi-Fi connection failed. Check SSID/password.");
        }
        return;
    }

    ma_serial_ui_error(&s_ui, "Unknown command. Type /help.");
}

void app_main(void)
{
    char profile_name[MA_CFG_NAME_MAX] = {0};
    char input_buf[MA_INPUT_CAP];
    nvs_handle_t h;
    ma_wifi_esp32_info wifi;
    ma_status st;

    init_nvs();
#if CONFIG_MA_QUIET_IDF_LOGS
    esp_log_level_set("*", ESP_LOG_WARN);
#endif
    ma_serial_ui_init(&s_ui, CONFIG_MA_ENABLE_ANSI_UI);

    load_embedded_profiles();

    snprintf(profile_name, sizeof(profile_name), "%s", CONFIG_MA_DEFAULT_PROFILE);
    snprintf(s_wifi_ssid, sizeof(s_wifi_ssid), "%s", CONFIG_MA_WIFI_SSID);
    snprintf(s_wifi_pass, sizeof(s_wifi_pass), "%s", CONFIG_MA_WIFI_PASSWORD);

    if (nvs_open(MA_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_read_str_opt(h, "profile", profile_name, sizeof(profile_name));
        nvs_read_str_opt(h, "wifi_ssid", s_wifi_ssid, sizeof(s_wifi_ssid));
        nvs_read_str_opt(h, "wifi_pass", s_wifi_pass, sizeof(s_wifi_pass));
        nvs_close(h);
    }

    select_profile(profile_name, true);
    st = configure_agent();
    if (st != MA_OK) {
        ma_serial_ui_error(&s_ui, ma_status_str(st));
        return;
    }
    ma_http_esp32_init(&s_http);
    ma_wifi_esp32_init();

    if (s_wifi_ssid[0]) {
        ma_serial_ui_info(&s_ui, "Connecting to Wi-Fi...");
        if (ma_wifi_esp32_connect(s_wifi_ssid, s_wifi_pass, 15000) != MA_OK) {
            ma_serial_ui_error(&s_ui, "Initial Wi-Fi connection timed out.");
        }
    }

    ma_wifi_esp32_get_info(&wifi);
    ma_serial_ui_banner(&s_ui, &s_active_profile, &wifi);

    for (;;) {
        uint32_t len = ma_serial_ui_read_line(&s_ui, "You > ",
                                              input_buf, sizeof(input_buf));
        if (len == 0) continue;

        if (input_buf[0] == '/') {
            handle_command(input_buf);
            continue;
        }

        ma_wifi_esp32_get_info(&wifi);
        if (!wifi.connected) {
            ma_serial_ui_error(&s_ui, "Wi-Fi not connected. Run /wifi <ssid> <password>");
            continue;
        }
        if (!s_active_profile.base_url[0] || !s_active_profile.model[0]) {
            ma_serial_ui_error(&s_ui, "Profile missing base_url or model.");
            continue;
        }
        if (!s_active_profile.api_key[0]) {
            ma_serial_ui_error(&s_ui, "API key not configured. Run /key <api_key>");
            continue;
        }

        st = ma_agent_user(&s_agent, (const uint8_t *)input_buf, len);
        if (st == MA_ERR_FULL) {
            ma_serial_ui_error(&s_ui, "Input too long for context arena. Use /reset if needed.");
            continue;
        }
        if (st != MA_OK) {
            ma_serial_ui_error(&s_ui, ma_status_str(st));
            ma_agent_reset(&s_agent);
            continue;
        }

        {
            ma_http_esp32_result res;
            ma_serial_ui_begin_turn(&s_ui);
            st = ma_http_esp32_run(&s_http, &s_agent, &s_active_profile,
                                   ma_serial_ui_event_cb, &s_ui, &res);
            ma_serial_ui_turn_summary(&s_ui, &s_agent, &res, st);
            if (st != MA_OK && ma_agent_get_state(&s_agent) != MA_STATE_IDLE) {
                ma_agent_reset(&s_agent);
            }
        }
    }
}
