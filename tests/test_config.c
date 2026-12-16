/* test_config.c - cross-platform config parsing + defaults + lookup. */
#include "ma_config.h"
#include <stdio.h>
#include <string.h>

static int fails = 0;
#define CHECK(cond) do { if (!(cond)) { \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); fails++; } } while (0)

static const char *cfg_text =
    "# global comment\n"
    "[openai]\n"
    "protocol = openai\n"
    "base_url = https://api.openai.com/\n"
    "model = gpt-4o-mini\n"
    "api_key_env = OPENAI_API_KEY\n"
    "max_tokens = 2048\n"
    "\n"
    "[deepseek]\n"
    "protocol = openai\n"
    "base_url = https://api.deepseek.com\n"
    "model = deepseek-chat\n"
    "api_key = sk-test-123\n"
    "header = HTTP-Referer: https://example.invalid\n"
    "\n"
    "[claude]\n"
    "protocol = anthropic\n"
    "base_url = https://api.anthropic.com\n"
    "model = claude-3-5-sonnet\n"
    "api_key = ${ANTHROPIC_API_KEY}\n"
    "\n"
    "[gemini]\n"
    "protocol = gemini\n"
    "base_url = https://generativelanguage.googleapis.com\n"
    "model = gemini-1.5-flash\n";

int main(void)
{
    ma_profile prof[8];
    uint32_t err_line = 0;
    int n = ma_config_parse(prof, 8, cfg_text, (uint32_t)strlen(cfg_text), &err_line);
    CHECK(n == 4);
    CHECK(err_line == 0);

    CHECK(strcmp(prof[0].name, "openai") == 0);
    CHECK(prof[0].protocol == MA_PROTO_OPENAI);
    CHECK(strcmp(prof[0].base_url, "https://api.openai.com") == 0); /* slash stripped */
    CHECK(strcmp(prof[0].path, "/v1/chat/completions") == 0);        /* default */
    CHECK(strcmp(prof[0].auth_header, "Authorization") == 0);
    CHECK(strcmp(prof[0].auth_prefix, "Bearer ") == 0);
    CHECK(prof[0].max_tokens == 2048);
    CHECK(strcmp(prof[0].api_key_env, "OPENAI_API_KEY") == 0);

    CHECK(prof[1].protocol == MA_PROTO_OPENAI);
    CHECK(strcmp(prof[1].api_key, "sk-test-123") == 0);
    CHECK(prof[1].extra_header_count == 1);
    CHECK(strcmp(prof[1].extra_headers[0],
                 "HTTP-Referer: https://example.invalid") == 0);

    CHECK(prof[2].protocol == MA_PROTO_ANTHROPIC);
    CHECK(strcmp(prof[2].path, "/v1/messages") == 0);
    CHECK(strcmp(prof[2].auth_header, "x-api-key") == 0);
    CHECK(prof[2].auth_prefix[0] == 0);

    CHECK(prof[3].protocol == MA_PROTO_GEMINI);
    CHECK(strcmp(prof[3].auth_header, "x-goog-api-key") == 0);

    {
        char url[512];
        CHECK(ma_profile_endpoint(&prof[0], url, sizeof(url)) == MA_OK);
        CHECK(strcmp(url, "https://api.openai.com/v1/chat/completions") == 0);
        CHECK(ma_profile_endpoint(&prof[3], url, sizeof(url)) == MA_OK);
        CHECK(strcmp(url,
            "https://generativelanguage.googleapis.com/v1beta/models/"
            "gemini-1.5-flash:streamGenerateContent?alt=sse") == 0);
    }

    /* lookup */
    CHECK(ma_config_find(prof, 4, "claude") == &prof[2]);
    CHECK(ma_config_find(prof, 4, "nope") == NULL);
    CHECK(ma_config_find(prof, 4, NULL) == &prof[0]);

    /* protocol string mapping */
    CHECK(ma_protocol_from_str("openai") == MA_PROTO_OPENAI);
    CHECK(ma_protocol_from_str("anthropic") == MA_PROTO_ANTHROPIC);
    CHECK(ma_protocol_from_str("gemini") == MA_PROTO_GEMINI);
    CHECK(ma_protocol_from_str("bogus") == -1);
    CHECK(strcmp(ma_status_str(MA_ERR_NET), "network-error") == 0);
    CHECK(strcmp(ma_status_str(MA_ERR_HTTP), "http-error") == 0);

    {
        char url[8];
        CHECK(ma_profile_endpoint(&prof[0], url, sizeof(url)) == MA_ERR_OVERFLOW);
    }

    /* syntax error: unknown protocol */
    {
        const char *bad = "[x]\nprotocol = nope\n";
        CHECK(ma_config_parse(prof, 8, bad, (uint32_t)strlen(bad), &err_line) == -1);
        CHECK(err_line == 2);
    }
    /* syntax error: key before any section */
    {
        const char *bad = "model = x\n";
        CHECK(ma_config_parse(prof, 8, bad, (uint32_t)strlen(bad), &err_line) == -1);
    }
    /* empty config -> 0 profiles */
    CHECK(ma_config_parse(prof, 8, "# only comment\n", 15, &err_line) == 0);

    if (fails) { printf("test_config: %d FAILURES\n", fails); return 1; }
    printf("test_config: all passed\n");
    return 0;
}
