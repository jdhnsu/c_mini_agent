/*
 * ma_config.h - cross-platform provider configuration.
 *
 * Format: simple line-based "key = value" with [profile] sections. Chosen for
 * ease on Linux / Windows / STM32 / ESP32: no recursion, one line buffer, human
 * friendly, trivially embeddable as a const string in Flash on MCUs.
 *
 *   # comment
 *   [openai]
 *   protocol   = openai            # openai | anthropic | gemini
 *   base_url   = https://api.openai.com
 *   model      = gpt-4o-mini
 *   api_key_env= OPENAI_API_KEY    # read key from environment (preferred)
 *   # api_key  = sk-...            # or literal; ${ENV} interpolation supported
 *   max_tokens = 1024
 *
 *   [deepseek]
 *   protocol = openai              # OpenAI-compatible wire dialect
 *   base_url = https://api.deepseek.com
 *   model    = deepseek-chat
 *   api_key_env = DEEPSEEK_API_KEY
 *
 * Parsing from memory is PURE (string.h only) so it runs on bare MCU. File and
 * environment helpers live in ma_config_host.c (host OS only).
 */
#ifndef MA_CONFIG_H
#define MA_CONFIG_H

#include "ma_common.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MA_CFG_NAME_MAX   32
#define MA_CFG_PROTO_MAX  16
#define MA_CFG_URL_MAX    160
#define MA_CFG_PATH_MAX   96
#define MA_CFG_MODEL_MAX  64
#define MA_CFG_KEY_MAX    192
#define MA_CFG_HDR_MAX    48
#define MA_CFG_HDR_LINE_MAX 96
#define MA_CFG_EXTRA_HEADERS 4
#define MA_CFG_URL_BUILT_MAX 512

/* ma_protocol enum lives in ma_common.h (shared with the agent core). */

typedef struct {
    char name[MA_CFG_NAME_MAX];
    ma_protocol protocol;
    char base_url[MA_CFG_URL_MAX];   /* scheme://host[:port], no trailing slash */
    char path[MA_CFG_PATH_MAX];      /* endpoint path; default per protocol   */
    char model[MA_CFG_MODEL_MAX];
    char api_key[MA_CFG_KEY_MAX];    /* resolved literal key (may be empty)   */
    char api_key_env[MA_CFG_KEY_MAX];/* env var name to read key from         */
    char auth_header[MA_CFG_HDR_MAX];/* Authorization / x-api-key / ...       */
    char auth_prefix[16];            /* "Bearer " or ""                       */
    char extra_headers[MA_CFG_EXTRA_HEADERS][MA_CFG_HDR_LINE_MAX];
    uint8_t extra_header_count;
    uint8_t auth_query;              /* 1 = append ?key=<key> (gemini alt)    */
    int32_t max_tokens;              /* <=0 = provider default                */
    int32_t timeout_ms;              /* <=0 = default                         */
} ma_profile;

/* Parse config text into out[0..max). Returns number of profiles, or -1 on
 * syntax error (err_line set if non-NULL). Pure: no OS calls. */
int ma_config_parse(ma_profile *out, uint32_t max,
                    const char *text, uint32_t len, uint32_t *err_line);

/* Fill protocol defaults (path/auth) for fields left empty. Pure. */
void ma_profile_defaults(ma_profile *p);

/* Find profile by name; NULL if absent. If name==NULL, return first. */
ma_profile *ma_config_find(ma_profile *arr, uint32_t n, const char *name);

/* Map protocol string -> enum; returns -1 if unknown. */
int ma_protocol_from_str(const char *s);
const char *ma_protocol_str(ma_protocol p);

/* Build the provider endpoint, including the Gemini model/method and optional
 * auth_query. Replaces {model} in a configured path. */
ma_status ma_profile_endpoint(const ma_profile *p, char *out, uint32_t cap);

#ifdef __cplusplus
}
#endif
#endif
