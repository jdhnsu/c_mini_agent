/* ma_config_host.c - host-OS config helpers (file I/O + getenv). Host only. */
#include "ma_config_host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int ma_config_load_file(const char *path, ma_profile *out, uint32_t max,
                        uint32_t *err_line)
{
    FILE *f = fopen(path, "rb");
    long sz;
    char *buf;
    int n;
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    sz = ftell(f);
    if (sz < 0 || sz > 1024 * 1024) { fclose(f); return -1; }
    rewind(f);
    buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return -1; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf); fclose(f); return -1;
    }
    fclose(f);
    buf[sz] = 0;
    n = ma_config_parse(out, max, buf, (uint32_t)sz, err_line);
    free(buf);
    return n;
}

int ma_profile_resolve_key(ma_profile *p)
{
    /* ${ENV} interpolation inside api_key */
    if (p->api_key[0]) {
        const char *d = strstr(p->api_key, "${");
        if (d) {
            const char *e = strchr(d + 2, '}');
            if (e) {
                char var[MA_CFG_KEY_MAX];
                uint32_t vn = (uint32_t)(e - (d + 2));
                const char *val;
                char resolved[MA_CFG_KEY_MAX];
                uint32_t pre = (uint32_t)(d - p->api_key);
                uint32_t post = (uint32_t)strlen(e + 1);
                if (vn >= sizeof(var)) vn = sizeof(var) - 1;
                memcpy(var, d + 2, vn); var[vn] = 0;
                val = getenv(var);
                if (!val) val = "";
                if (pre + strlen(val) + post < sizeof(resolved)) {
                    memcpy(resolved, p->api_key, pre);
                    strcpy(resolved + pre, val);
                    strcpy(resolved + pre + strlen(val), e + 1);
                    strcpy(p->api_key, resolved);
                }
            }
        }
    } else if (p->api_key_env[0]) {
        const char *val = getenv(p->api_key_env);
        if (val) {
            strncpy(p->api_key, val, sizeof(p->api_key) - 1);
            p->api_key[sizeof(p->api_key) - 1] = 0;
        }
    }
    return p->api_key[0] ? 1 : 0;
}

const char *ma_config_default_path(void)
{
    static char buf[512];
    const char *env = getenv("MA_CONFIG");
    const char *home;
    if (env && env[0]) {
        strncpy(buf, env, sizeof(buf) - 1); buf[sizeof(buf) - 1] = 0;
        return buf;
    }
    home = getenv("HOME");
    if (home && home[0]) {
        snprintf(buf, sizeof(buf), "%s/.config/mini_agent/config.ini", home);
        {
            FILE *f = fopen(buf, "rb");
            if (f) { fclose(f); return buf; }
        }
    }
    {
        FILE *f = fopen("mini_agent.ini", "rb");
        if (f) { fclose(f); strcpy(buf, "mini_agent.ini"); return buf; }
    }
    return NULL;
}
