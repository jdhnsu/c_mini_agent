/* ma_config.c - pure config parsing (string.h only). Runs on bare MCU. */
#include "ma_config.h"
#include <string.h>

int ma_protocol_from_str(const char *s)
{
    if (strcmp(s, "openai") == 0) return MA_PROTO_OPENAI;
    if (strcmp(s, "anthropic") == 0) return MA_PROTO_ANTHROPIC;
    if (strcmp(s, "gemini") == 0) return MA_PROTO_GEMINI;
    return -1;
}

const char *ma_protocol_str(ma_protocol p)
{
    switch (p) {
    case MA_PROTO_OPENAI: return "openai";
    case MA_PROTO_ANTHROPIC: return "anthropic";
    case MA_PROTO_GEMINI: return "gemini";
    default: return "openai";
    }
}

static bool is_ws(char c) { return c == ' ' || c == '\t' || c == '\r'; }

/* trim [s,e) in place; returns start, sets *end */
static const char *trim(const char *s, const char *e, const char **end)
{
    while (s < e && is_ws(*s)) s++;
    while (e > s && is_ws(e[-1])) e--;
    *end = e;
    return s;
}

static void copy_field(char *dst, uint32_t cap, const char *s, const char *e)
{
    uint32_t n = (uint32_t)(e - s);
    if (n >= cap) n = cap - 1;
    memcpy(dst, s, n);
    dst[n] = 0;
}

static uint32_t append_text(char *out, uint32_t cap, uint32_t off,
                            const char *s, uint32_t len)
{
    uint32_t n = len;
    if (off >= cap || n >= cap - off) return UINT32_MAX;
    memcpy(out + off, s, n);
    return off + n;
}

void ma_profile_defaults(ma_profile *p)
{
    if (p->path[0] == 0) {
        switch (p->protocol) {
        case MA_PROTO_ANTHROPIC: strcpy(p->path, "/v1/messages"); break;
        case MA_PROTO_GEMINI:
            strcpy(p->path, "/v1beta/models/"); break;  /* + model + method */
        default: strcpy(p->path, "/v1/chat/completions"); break;
        }
    }
    if (p->auth_header[0] == 0) {
        switch (p->protocol) {
        case MA_PROTO_ANTHROPIC:
            strcpy(p->auth_header, "x-api-key"); p->auth_prefix[0] = 0; break;
        case MA_PROTO_GEMINI:
            strcpy(p->auth_header, "x-goog-api-key"); p->auth_prefix[0] = 0; break;
        default:
            strcpy(p->auth_header, "Authorization");
            strcpy(p->auth_prefix, "Bearer "); break;
        }
    }
    if (p->timeout_ms <= 0) p->timeout_ms = 60000;
}

int ma_config_parse(ma_profile *out, uint32_t max,
                    const char *text, uint32_t len, uint32_t *err_line)
{
    const char *p = text, *end = text + len;
    uint32_t n = 0, line_no = 0;
    ma_profile *cur = NULL;

    if (err_line) *err_line = 0;
    if (!out || max == 0 || !text) return -1;

    while (p < end) {
        const char *ls = p, *le, *eq, *ks, *ke, *vs, *ve;
        line_no++;
        /* find end of line */
        le = p;
        while (le < end && *le != '\n') le++;
        p = (le < end) ? le + 1 : end;

        ls = trim(ls, le, &le);
        if (ls == le || *ls == '#' || *ls == ';') continue;  /* blank/comment */

        if (*ls == '[') {
            const char *rb = ls + 1;
            const char *re = rb;
            while (re < le && *re != ']') re++;
            if (re >= le) { if (err_line) *err_line = line_no; return -1; }
            if (n >= max) { if (err_line) *err_line = line_no; return -1; }
            cur = &out[n++];
            memset(cur, 0, sizeof(*cur));
            {
                const char *ns, *ne;
                ns = trim(rb, re, &ne);
                copy_field(cur->name, sizeof(cur->name), ns, ne);
            }
            cur->protocol = MA_PROTO_OPENAI;
            continue;
        }

        /* key = value */
        eq = ls;
        while (eq < le && *eq != '=') eq++;
        if (eq >= le) { if (err_line) *err_line = line_no; return -1; }
        ks = trim(ls, eq, &ke);
        vs = trim(eq + 1, le, &ve);
        if (ks == ke) { if (err_line) *err_line = line_no; return -1; }
        if (!cur) { if (err_line) *err_line = line_no; return -1; } /* no section */

        {
            char key[32];
            copy_field(key, sizeof(key), ks, ke);
            if (strcmp(key, "protocol") == 0) {
                char v[MA_CFG_PROTO_MAX];
                int pr;
                copy_field(v, sizeof(v), vs, ve);
                pr = ma_protocol_from_str(v);
                if (pr < 0) { if (err_line) *err_line = line_no; return -1; }
                cur->protocol = (ma_protocol)pr;
            } else if (strcmp(key, "base_url") == 0) {
                copy_field(cur->base_url, sizeof(cur->base_url), vs, ve);
                /* strip trailing slash */
                {
                    uint32_t l = (uint32_t)strlen(cur->base_url);
                    while (l && cur->base_url[l - 1] == '/') cur->base_url[--l] = 0;
                }
            } else if (strcmp(key, "path") == 0) {
                copy_field(cur->path, sizeof(cur->path), vs, ve);
            } else if (strcmp(key, "model") == 0) {
                copy_field(cur->model, sizeof(cur->model), vs, ve);
            } else if (strcmp(key, "api_key") == 0) {
                copy_field(cur->api_key, sizeof(cur->api_key), vs, ve);
            } else if (strcmp(key, "api_key_env") == 0) {
                copy_field(cur->api_key_env, sizeof(cur->api_key_env), vs, ve);
            } else if (strcmp(key, "auth_header") == 0) {
                copy_field(cur->auth_header, sizeof(cur->auth_header), vs, ve);
            } else if (strcmp(key, "auth_prefix") == 0) {
                copy_field(cur->auth_prefix, sizeof(cur->auth_prefix), vs, ve);
            } else if (strcmp(key, "header") == 0) {
                if (cur->extra_header_count >= MA_CFG_EXTRA_HEADERS) {
                    if (err_line) *err_line = line_no;
                    return -1;
                }
                copy_field(cur->extra_headers[cur->extra_header_count++],
                           MA_CFG_HDR_LINE_MAX, vs, ve);
            } else if (strcmp(key, "auth_query") == 0) {
                cur->auth_query = (uint8_t)(vs < ve && (*vs == '1' || *vs == 't'));
            } else if (strcmp(key, "max_tokens") == 0) {
                char v[24]; int32_t x = 0; uint32_t i;
                copy_field(v, sizeof(v), vs, ve);
                for (i = 0; v[i] >= '0' && v[i] <= '9'; i++) x = x * 10 + (v[i] - '0');
                cur->max_tokens = x;
            } else if (strcmp(key, "timeout_ms") == 0) {
                char v[24]; int32_t x = 0; uint32_t i;
                copy_field(v, sizeof(v), vs, ve);
                for (i = 0; v[i] >= '0' && v[i] <= '9'; i++) x = x * 10 + (v[i] - '0');
                cur->timeout_ms = x;
            }
            /* unknown keys ignored for forward compatibility */
        }
    }
    /* apply defaults */
    {
        uint32_t i;
        for (i = 0; i < n; i++) ma_profile_defaults(&out[i]);
    }
    return (int)n;
}

ma_profile *ma_config_find(ma_profile *arr, uint32_t n, const char *name)
{
    uint32_t i;
    if (n == 0) return NULL;
    if (!name) return &arr[0];
    for (i = 0; i < n; i++)
        if (strcmp(arr[i].name, name) == 0) return &arr[i];
    return NULL;
}

ma_status ma_profile_endpoint(const ma_profile *p, char *out, uint32_t cap)
{
    uint32_t off = 0, i = 0;
    const char *path;
    uint32_t path_len;
    bool model_done = false;
    bool has_query = false;
    if (!p || !out || cap == 0 || !p->base_url[0]) return MA_ERR_INVAL;
    if (p->protocol == MA_PROTO_GEMINI && !p->model[0]) return MA_ERR_INVAL;

    off = append_text(out, cap, off, p->base_url, (uint32_t)strlen(p->base_url));
    if (off == UINT32_MAX) return MA_ERR_OVERFLOW;
    path = p->path;
    path_len = (uint32_t)strlen(path);
    if (path_len && path[0] == '/' && off && out[off - 1] == '/') off--;
    if (path_len && path[0] != '/' && off && out[off - 1] != '/')
        off = append_text(out, cap, off, "/", 1);
    while (i < path_len) {
        if (path[i] == '?') has_query = true;
        if (path[i] == '{' && path_len - i >= 7 &&
            memcmp(path + i, "{model}", 7) == 0) {
            if (off == UINT32_MAX || !p->model[0]) return MA_ERR_INVAL;
            off = append_text(out, cap, off, p->model, (uint32_t)strlen(p->model));
            i += 7;
            model_done = true;
        } else {
            off = append_text(out, cap, off, path + i, 1);
            i++;
        }
        if (off == UINT32_MAX) return MA_ERR_OVERFLOW;
    }

    if (p->protocol == MA_PROTO_GEMINI && !model_done &&
        strstr(path, ":streamGenerateContent") == NULL) {
        if (off == 0 || out[off - 1] != '/' )
            off = append_text(out, cap, off, "/", 1);
        off = append_text(out, cap, off, p->model, (uint32_t)strlen(p->model));
        off = append_text(out, cap, off, ":streamGenerateContent", 22);
        if (off == UINT32_MAX) return MA_ERR_OVERFLOW;
        model_done = true;
    }
    if (p->protocol == MA_PROTO_GEMINI) {
        if (!has_query) off = append_text(out, cap, off, "?alt=sse", 8);
        else off = append_text(out, cap, off, "&alt=sse", 8);
        has_query = true;
    }
    if (p->auth_query && p->api_key[0]) {
        uint32_t j;
        off = append_text(out, cap, off, has_query ? "&key=" : "?key=", 5);
        if (off == UINT32_MAX) return MA_ERR_OVERFLOW;
        for (j = 0; p->api_key[j]; j++) {
            uint8_t c = (uint8_t)p->api_key[j];
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                c == '.' || c == '~') {
                off = append_text(out, cap, off, (const char *)&c, 1);
            } else {
                static const char hex[] = "0123456789ABCDEF";
                char enc[3];
                enc[0] = '%';
                enc[1] = hex[c >> 4];
                enc[2] = hex[c & 15u];
                off = append_text(out, cap, off, enc, 3);
            }
            if (off == UINT32_MAX) return MA_ERR_OVERFLOW;
        }
    }
    out[off] = '\0';
    return MA_OK;
}
