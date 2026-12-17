#define _POSIX_C_SOURCE 200809L
/* Linux host tool tests: validation, async bash and read-only tools. */
#include "ma_tools_linux.h"
#include "ma_tool_args.h"
#include "mini_agent.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

static int fails;
#define CHECK(c) do { if (!(c)) { \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void sleep_ms(uint32_t ms)
{
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000);
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

static const ma_tool_def *tool(ma_linux_tools *host, const char *name)
{
    ma_tools registry;
    registry.defs = host->defs;
    registry.count = 4;
    return ma_tools_find(&registry, (const uint8_t *)name,
                         (uint32_t)strlen(name));
}

static void run_sync(const ma_tool_def *def, const char *json,
                     uint8_t *out, uint32_t cap, ma_status expected)
{
    ma_tool_io io;
    char error[128];
    memset(&io, 0, sizeof(io));
    io.out = out;
    io.out_cap = cap;
    CHECK(def != NULL);
    CHECK(def->validate(def->user, (const uint8_t *)json,
                        (uint32_t)strlen(json), error, sizeof(error)) == MA_OK);
    CHECK(def->fn(def->user, (const uint8_t *)json,
                  (uint32_t)strlen(json), &io) == expected);
    if (expected == MA_OK) out[io.out_len] = 0;
}

int main(void)
{
    ma_linux_tools host;
    uint8_t out[32768];
    char error[128];
    const ma_tool_def *bash, *read, *list, *search;
    CHECK(ma_linux_tools_init(&host) == 4);
    bash = tool(&host, "bash");
    read = tool(&host, "read_file");
    list = tool(&host, "list_dir");
    search = tool(&host, "search_text");

    /* Typed argument parsing and range checks. */
    {
        char command[64];
        uint32_t value = 0;
        const char *command_json = "{\"command\":\"echo hi\"}";
        const char *limit_json = "{\"limit\":42}";
        const char *wrong_type = "{\"command\":7}";
        const char *bad_timeout =
            "{\"command\":\"x\",\"timeout_ms\":5}";
        CHECK(ma_tool_args_string((const uint8_t *)command_json,
                                  (uint32_t)strlen(command_json),
                                  "command", true, command,
                                  sizeof(command)) == MA_OK);
        CHECK(strcmp(command, "echo hi") == 0);
        CHECK(ma_tool_args_u32((const uint8_t *)limit_json,
                               (uint32_t)strlen(limit_json),
                               "limit", false, 1, &value) == MA_OK);
        CHECK(value == 42);
        CHECK(bash->validate(bash->user,
            (const uint8_t *)wrong_type, (uint32_t)strlen(wrong_type),
            error, sizeof(error)) == MA_ERR_INVAL);
        CHECK(bash->validate(bash->user,
            (const uint8_t *)bad_timeout, (uint32_t)strlen(bad_timeout),
            error, sizeof(error)) == MA_ERR_INVAL);
        CHECK(ma_tool_args_u32(
            (const uint8_t *)"{\"limit\":\"42\"}",
            (uint32_t)strlen("{\"limit\":\"42\"}"),
            "limit", false, 1, &value) == MA_ERR_INVAL);
    }

    /* Async process, stdout/stderr merge, progress and final metadata. */
    {
        ma_tool_io io;
        ma_status st = MA_AGAIN;
        const char *json =
            "{\"command\":\"printf first; sleep 0.05; printf second >&2\","
            "\"timeout_ms\":2000,\"max_output\":1024}";
        uint32_t guard = 0;
        uint32_t saw_progress = 0;
        memset(&io, 0, sizeof(io));
        io.out = out;
        io.out_cap = sizeof(out);
        CHECK(bash->validate(bash->user, (const uint8_t *)json,
                             (uint32_t)strlen(json), error, sizeof(error)) == MA_OK);
        CHECK(bash->fn(bash->user, (const uint8_t *)json,
                       (uint32_t)strlen(json), &io) == MA_AGAIN);
        saw_progress += io.out_len > 0 && io.progress;
        while (st == MA_AGAIN && guard++ < 500) {
            memset(&io, 0, sizeof(io));
            io.out = out;
            io.out_cap = sizeof(out);
            st = bash->poll(bash->user, &io);
            if (st == MA_AGAIN) saw_progress += io.out_len > 0 && io.progress;
            sleep_ms(5);
        }
        CHECK(st == MA_OK);
        CHECK(io.exit_code == 0);
        out[io.out_len] = 0;
        CHECK(strstr((char *)out, "first") != NULL);
        CHECK(strstr((char *)out, "second") != NULL);
        CHECK(saw_progress > 0);
    }

    /* Timeout terminates and reaps the process group. */
    {
        ma_tool_io io;
        ma_status st = MA_AGAIN;
        const char *json = "{\"command\":\"sleep 5\",\"timeout_ms\":1000}";
        uint32_t guard = 0;
        memset(&io, 0, sizeof(io));
        io.out = out;
        io.out_cap = sizeof(out);
        CHECK(bash->fn(bash->user, (const uint8_t *)json,
                       (uint32_t)strlen(json), &io) == MA_AGAIN);
        while (st == MA_AGAIN && guard++ < 500) {
            memset(&io, 0, sizeof(io));
            io.out = out;
            io.out_cap = sizeof(out);
            st = bash->poll(bash->user, &io);
            sleep_ms(5);
        }
        CHECK(st == MA_OK && io.exit_code == 124);
    }

    {
        const char *path = "build/tool_fixture.txt";
        FILE *file = fopen(path, "wb");
        CHECK(file != NULL);
        if (file) {
            fputs("alpha\nneedle beta\ngamma needle\n", file);
            fclose(file);
        }
        run_sync(read, "{\"path\":\"build/tool_fixture.txt\",\"offset\":2,\"limit\":2}",
                 out, sizeof(out), MA_OK);
        CHECK(strstr((char *)out, "needle beta") != NULL);
        run_sync(list, "{\"path\":\"build\",\"limit\":20}",
                 out, sizeof(out), MA_OK);
        CHECK(strstr((char *)out, "tool_fixture.txt") != NULL);
        run_sync(search,
                 "{\"pattern\":\"needle\",\"path\":\"build/tool_fixture.txt\","
                 "\"limit\":20}",
                 out, sizeof(out), MA_OK);
        CHECK(strstr((char *)out, ":2:needle beta") != NULL);
        CHECK(strstr((char *)out, ":3:gamma needle") != NULL);
    }

    /* Full agent loop: async bash tool -> result -> second model request. */
    {
        static ma_msg slots[16];
        static uint8_t text[8192], req[2048], line[1024], draft[4096];
        static ma_event events[64];
        static uint8_t toolout[MA_BASH_OUTPUT_MAX];
        ma_agent_cfg cfg;
        ma_agent agent;
        const char *response =
            "data: {\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,"
            "\"id\":\"bash_1\",\"function\":{\"name\":\"bash\","
            "\"arguments\":\"{\\\"command\\\":\\\"printf agent-tool\\\","
            "\\\"timeout_ms\\\":2000}\"}}]},\"finish_reason\":\"tool_calls\"}]}\n"
            "data: [DONE]\n";
        const char *final =
            "data: {\"choices\":[{\"delta\":{\"content\":\"done\"},"
            "\"finish_reason\":\"stop\"}]}\n"
            "data: [DONE]\n";
        uint32_t off, got;
        int begin = 0, progress = 0, end = 0;
        memset(&cfg, 0, sizeof(cfg));
        cfg.msg_slots = slots; cfg.max_msgs = 16;
        cfg.text_buf = text; cfg.text_cap = sizeof(text);
        cfg.model = "mock";
        cfg.tools = host.defs; cfg.tool_count = 4;
        cfg.tool_out = toolout; cfg.tool_out_cap = sizeof(toolout);
        cfg.draft_buf = draft; cfg.draft_cap = sizeof(draft);
        cfg.req_buf = req; cfg.req_cap = sizeof(req);
        cfg.line_buf = line; cfg.line_cap = sizeof(line);
        cfg.events = events; cfg.event_cap = 64;
        CHECK(ma_agent_init(&agent, &cfg) == MA_OK);
        CHECK(ma_agent_user(&agent, (const uint8_t *)"run it", 6) == MA_OK);
        while (ma_agent_get_state(&agent) == MA_STATE_BUILD_REQ) {
            ma_status st = ma_agent_step(&agent);
            CHECK(st == MA_OK || st == MA_AGAIN);
            while (ma_agent_read_request(&agent, out, 256)) {}
        }
        off = 0;
        while (off < strlen(response)) {
            got = ma_agent_feed_response(&agent,
                (const uint8_t *)response + off,
                (uint32_t)strlen(response) - off);
            off += got;
            CHECK(got > 0);
        }
        CHECK(ma_agent_get_state(&agent) == MA_STATE_EXEC_TOOLS);
        while (ma_agent_get_state(&agent) == MA_STATE_EXEC_TOOLS) {
            ma_event ev;
            ma_status st = ma_agent_step(&agent);
            CHECK(st == MA_OK || st == MA_AGAIN);
            while (ma_agent_poll_event(&agent, &ev)) {
                if (ev.kind == MA_EV_TOOL_BEGIN) begin++;
                if (ev.kind == MA_EV_TOOL_PROGRESS) progress++;
                if (ev.kind == MA_EV_TOOL_END) end++;
            }
            sleep_ms(2);
        }
        CHECK(begin == 1 && progress >= 1 && end == 1);
        CHECK(ma_agent_get_state(&agent) == MA_STATE_BUILD_REQ);
        while (ma_agent_get_state(&agent) == MA_STATE_BUILD_REQ) {
            ma_status st = ma_agent_step(&agent);
            CHECK(st == MA_OK || st == MA_AGAIN);
            while (ma_agent_read_request(&agent, out, 256)) {}
        }
        off = 0;
        while (off < strlen(final)) {
            got = ma_agent_feed_response(&agent, (const uint8_t *)final + off,
                                         (uint32_t)strlen(final) - off);
            off += got;
            CHECK(got > 0);
        }
        CHECK(ma_agent_get_state(&agent) == MA_STATE_IDLE);
    }

    if (fails) { printf("test_tools: %d FAILURES\n", fails); return 1; }
    printf("test_tools: all passed\n");
    return 0;
}
