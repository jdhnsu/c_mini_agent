/* ma_config_host.h - host-OS config helpers (file I/O + environment).
 * NOT for bare MCU; on MCU embed config as a const string and use
 * ma_config_parse() directly. */
#ifndef MA_CONFIG_HOST_H
#define MA_CONFIG_HOST_H

#include "ma_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Read a config file and parse it. Returns profile count or -1. */
int ma_config_load_file(const char *path, ma_profile *out, uint32_t max,
                        uint32_t *err_line);

/* Resolve api_key: if empty, read from api_key_env; expand ${ENV} in api_key.
 * Uses getenv. Returns 1 if a non-empty key is present afterwards. */
int ma_profile_resolve_key(ma_profile *p);

/* Default config search path: $MA_CONFIG, else ~/.config/mini_agent/config.ini,
 * else ./mini_agent.ini. Returns static buffer or NULL. */
const char *ma_config_default_path(void);

#ifdef __cplusplus
}
#endif
#endif
