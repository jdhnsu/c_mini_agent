/* api_client.c - call a configured real provider through the Linux adapter. */
#include "mini_agent.h"
#include "ma_config_host.h"
#include "ma_http_linux.h"
#include "ma_prov.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static ma_msg slots[16];
static uint8_t text[8192], req[2048], line[2048], draft[8192], toolout[256];
static ma_event events[64];
static ma_pstream provider_stream;

static int print_event(void *user, const ma_event *event)
{
    (void)user;
    if (event->kind == MA_EV_DELTA) {
        fwrite(event->data, 1, event->len, stdout);
        fflush(stdout);
    } else if (event->kind == MA_EV_DONE) {
        printf("\n[done: %.*s]\n", (int)event->len, (const char *)event->data);
    } else if (event->kind == MA_EV_ERROR) {
        fprintf(stderr, "agent error: %s\n", ma_status_str((ma_status)event->code));
        return 1;
    } else if (event->kind == MA_EV_TOOL_BEGIN) {
        fprintf(stderr, "provider requested unregistered tool: %.*s\n",
                (int)event->len, (const char *)event->data);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    ma_profile profiles[16];
    ma_profile *profile;
    const char *config_path = getenv("MA_CONFIG");
    const char *profile_name = argc > 1 ? argv[1] : getenv("MA_PROFILE");
    const char *prompt = argc > 2 ? argv[2] : "Reply with one short sentence.";
    ma_agent_cfg cfg;
    ma_agent agent;
    ma_http_linux http;
    ma_http_result result;
    uint32_t err_line = 0;
    int count;
    ma_status st;

    memset(&result, 0, sizeof(result));
    if (!config_path) config_path = ma_config_default_path();
    if (!config_path) {
        fprintf(stderr,
                "config not found; set MA_CONFIG or create mini_agent.ini\n");
        return 2;
    }
    count = ma_config_load_file(config_path, profiles, 16, &err_line);
    if (count < 0) {
        fprintf(stderr, "cannot load %s (line %u)\n", config_path, err_line);
        return 2;
    }
    profile = ma_config_find(profiles, (uint32_t)count, profile_name);
    if (!profile) {
        fprintf(stderr, "profile '%s' not found\n", profile_name ? profile_name : "");
        return 2;
    }
    if (!ma_profile_resolve_key(profile)) {
        fprintf(stderr, "API key missing for profile '%s'\n", profile->name);
        return 2;
    }
    if (!profile->model[0] || !profile->base_url[0]) {
        fprintf(stderr, "profile '%s' needs model and base_url\n", profile->name);
        return 2;
    }

    memset(&cfg, 0, sizeof(cfg));
    cfg.msg_slots = slots;
    cfg.max_msgs = 16;
    cfg.text_buf = text;
    cfg.text_cap = sizeof(text);
    cfg.model = profile->model;
    cfg.tool_out = toolout;
    cfg.tool_out_cap = sizeof(toolout);
    cfg.draft_buf = draft;
    cfg.draft_cap = sizeof(draft);
    cfg.req_buf = req;
    cfg.req_cap = sizeof(req);
    cfg.line_buf = line;
    cfg.line_cap = sizeof(line);
    cfg.events = events;
    cfg.event_cap = 64;
    cfg.protocol = (uint8_t)profile->protocol;
    cfg.prov = &provider_stream;
    cfg.max_tokens = profile->max_tokens;

    st = ma_agent_init(&agent, &cfg);
    if (st != MA_OK) {
        fprintf(stderr, "agent init: %s\n", ma_status_str(st));
        return 1;
    }
    st = ma_agent_user(&agent, (const uint8_t *)prompt,
                       (uint32_t)strlen(prompt));
    if (st == MA_OK) st = ma_http_linux_init(&http);
    if (st == MA_OK) {
        st = ma_http_linux_run(&http, &agent, profile,
                               print_event, NULL, &result);
        ma_http_linux_close(&http);
    }
    if (st != MA_OK) {
        fprintf(stderr, "request failed: %s (HTTP %ld, transport %d): %s\n",
                ma_status_str(st), result.http_code, result.transport_code,
                result.message);
        return 1;
    }
    fprintf(stderr, "requests=%u http=%ld prompt_tokens=%lld completion_tokens=%lld\n",
            result.requests, result.http_code,
            (long long)agent.prompt_tokens, (long long)agent.completion_tokens);
    return 0;
}
