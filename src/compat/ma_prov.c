/* compat/ma_prov.c - Anthropic / Gemini SSE response parsers.
 * Frame SSE lines, parse each data JSON with ma_json + ma_route, and feed the
 * core through the normalized ma_agent_on_* API. Pure (string.h only). */
#include "ma_prov.h"
#include <string.h>

/* ---- path ids ---- */
enum {
    /* anthropic */
    AP_TYPE = 0, AP_INDEX, AP_DTYPE, AP_TEXT, AP_PJSON,
    AP_CBTYPE, AP_CBID, AP_CBNAME, AP_STOP, AP_OUTTOK, AP_INTOK,
    /* gemini */
    GP_TEXT = 0, GP_FNAME, GP_FINISH, GP_PTOK, GP_CTOK
};

static void step_key(ma_route_step *st, const char *k)
{
    uint32_t n = (uint32_t)strlen(k);
    st->kind = MA_RS_KEY; st->klen = (uint8_t)n;
    st->hash = ma_fnv1a(k, n); st->index = 0;
}
static void step_any(ma_route_step *st)
{
    st->kind = MA_RS_ANY_INDEX; st->klen = 0; st->hash = 0; st->index = 0;
}

/* accumulate a short string into buf; act on STR_END in the caller */
static void acc(char *buf, uint8_t *len, uint8_t cap, const ma_json_event *ev)
{
    if (ev->type == MA_JEV_STR_BEGIN) *len = 0;
    else if (ev->type == MA_JEV_STR_DATA) {
        if ((uint32_t)*len + ev->len < cap) {
            memcpy(buf + *len, ev->data, ev->len);
            *len = (uint8_t)(*len + ev->len);
        }
    }
}

/* ============================ ANTHROPIC sinks =========================== */
static void ap_type(void *u, const ma_json_event *ev)
{
    ma_prov_ctx *c = (ma_prov_ctx *)u;
    acc(c->type, &c->type_len, sizeof(c->type), ev);
    if (ev->type == MA_JEV_STR_END) {
        c->type[c->type_len] = 0;
        if (strcmp(c->type, "message_stop") == 0) ma_agent_on_done(c->a);
    }
}
static void ap_index(void *u, const ma_json_event *ev)
{
    ma_prov_ctx *c = (ma_prov_ctx *)u;
    if (ev->type == MA_JEV_NUMBER && (ev->flags & MA_JF_INT))
        c->index = (int32_t)ev->i64;
}
static void ap_dtype(void *u, const ma_json_event *ev)
{
    ma_prov_ctx *c = (ma_prov_ctx *)u;
    acc(c->dtype, &c->dtype_len, sizeof(c->dtype), ev);
    if (ev->type == MA_JEV_STR_END) c->dtype[c->dtype_len] = 0;
}
static void ap_text(void *u, const ma_json_event *ev)
{
    ma_prov_ctx *c = (ma_prov_ctx *)u;
    if (ev->type == MA_JEV_STR_DATA && ev->len &&
        strcmp(c->type, "content_block_delta") == 0 &&
        strcmp(c->dtype, "text_delta") == 0)
        ma_agent_on_content(c->a, ev->data, ev->len);
}
static void ap_pjson(void *u, const ma_json_event *ev)
{
    ma_prov_ctx *c = (ma_prov_ctx *)u;
    if (ev->type == MA_JEV_STR_DATA && ev->len &&
        strcmp(c->dtype, "input_json_delta") == 0 &&
        c->index >= 0 && c->index < 8 && c->is_tool[c->index])
        ma_agent_on_tool_args(c->a, (uint32_t)c->tool_map[c->index], ev->data, ev->len);
}
static void ap_cbtype(void *u, const ma_json_event *ev)
{
    ma_prov_ctx *c = (ma_prov_ctx *)u;
    acc(c->cbtype, &c->cbtype_len, sizeof(c->cbtype), ev);
    if (ev->type == MA_JEV_STR_END) {
        c->cbtype[c->cbtype_len] = 0;
        if (strcmp(c->cbtype, "tool_use") == 0 && c->index >= 0 && c->index < 8) {
            c->is_tool[c->index] = 1;
            c->tool_map[c->index] = (int8_t)c->tool_counter++;
        }
    }
}
static void ap_cbid(void *u, const ma_json_event *ev)
{
    ma_prov_ctx *c = (ma_prov_ctx *)u;
    if (ev->type == MA_JEV_STR_DATA && ev->len &&
        c->index >= 0 && c->index < 8 && c->is_tool[c->index])
        ma_agent_on_tool_id(c->a, (uint32_t)c->tool_map[c->index], ev->data, ev->len);
}
static void ap_cbname(void *u, const ma_json_event *ev)
{
    ma_prov_ctx *c = (ma_prov_ctx *)u;
    if (ev->type == MA_JEV_STR_DATA && ev->len &&
        c->index >= 0 && c->index < 8 && c->is_tool[c->index])
        ma_agent_on_tool_name(c->a, (uint32_t)c->tool_map[c->index], ev->data, ev->len);
}
static void ap_stop(void *u, const ma_json_event *ev)
{
    ma_prov_ctx *c = (ma_prov_ctx *)u;
    acc(c->stop, &c->stop_len, sizeof(c->stop), ev);
    if (ev->type == MA_JEV_STR_END) {
        c->stop[c->stop_len] = 0;
        if (strcmp(c->stop, "end_turn") == 0)
            ma_agent_on_finish(c->a, (const uint8_t *)"stop", 4);
        else if (strcmp(c->stop, "tool_use") == 0)
            ma_agent_on_finish(c->a, (const uint8_t *)"tool_calls", 10);
        else if (strcmp(c->stop, "max_tokens") == 0)
            ma_agent_on_finish(c->a, (const uint8_t *)"length", 6);
        else
            ma_agent_on_finish(c->a, (const uint8_t *)c->stop, c->stop_len);
    }
}
static void ap_outtok(void *u, const ma_json_event *ev)
{
    if (ev->type == MA_JEV_NUMBER && (ev->flags & MA_JF_INT))
        ma_agent_on_completion_tokens(((ma_prov_ctx *)u)->a, ev->i64);
}
static void ap_intok(void *u, const ma_json_event *ev)
{
    if (ev->type == MA_JEV_NUMBER && (ev->flags & MA_JF_INT))
        ma_agent_on_prompt_tokens(((ma_prov_ctx *)u)->a, ev->i64);
}

/* ============================= GEMINI sinks ============================= */
static void gp_text(void *u, const ma_json_event *ev)
{
    ma_prov_ctx *c = (ma_prov_ctx *)u;
    if (ev->type == MA_JEV_STR_DATA && ev->len) {
        c->gem_text_seen = 1;
        ma_agent_on_content(c->a, ev->data, ev->len);
    }
}
static void gp_fname(void *u, const ma_json_event *ev)
{
    ma_prov_ctx *c = (ma_prov_ctx *)u;
    acc(c->gem_fc_name, &c->gem_fc_name_len, sizeof(c->gem_fc_name), ev);
    if (ev->type == MA_JEV_STR_END) {
        c->gem_fc_name[c->gem_fc_name_len] = 0;
        c->gem_fc_seen = 1;
    }
}
static void gp_finish(void *u, const ma_json_event *ev)
{
    ma_prov_ctx *c = (ma_prov_ctx *)u;
    acc(c->stop, &c->stop_len, sizeof(c->stop), ev);
    if (ev->type == MA_JEV_STR_END) {
        c->stop[c->stop_len] = 0;
        c->gem_finish_seen = 1;
        if (strcmp(c->stop, "STOP") == 0)
            ma_agent_on_finish(c->a, (const uint8_t *)"stop", 4);
        else if (strcmp(c->stop, "MAX_TOKENS") == 0)
            ma_agent_on_finish(c->a, (const uint8_t *)"length", 6);
        else
            ma_agent_on_finish(c->a, (const uint8_t *)"stop", 4);
    }
}
static void gp_ptok(void *u, const ma_json_event *ev)
{
    if (ev->type == MA_JEV_NUMBER && (ev->flags & MA_JF_INT))
        ma_agent_on_prompt_tokens(((ma_prov_ctx *)u)->a, ev->i64);
}
static void gp_ctok(void *u, const ma_json_event *ev)
{
    if (ev->type == MA_JEV_NUMBER && (ev->flags & MA_JF_INT))
        ma_agent_on_completion_tokens(((ma_prov_ctx *)u)->a, ev->i64);
}

/* ---- path table construction ---- */
static void build_anthropic_paths(ma_pstream *p)
{
    ma_route_path *q;
    q = &p->paths[AP_TYPE];  step_key(&q->steps[0], "type");
    q->nsteps = 1; q->sink = ap_type; q->user = &p->ctx;
    q = &p->paths[AP_INDEX]; step_key(&q->steps[0], "index");
    q->nsteps = 1; q->sink = ap_index; q->user = &p->ctx;
    q = &p->paths[AP_DTYPE]; step_key(&q->steps[0], "delta"); step_key(&q->steps[1], "type");
    q->nsteps = 2; q->sink = ap_dtype; q->user = &p->ctx;
    q = &p->paths[AP_TEXT];  step_key(&q->steps[0], "delta"); step_key(&q->steps[1], "text");
    q->nsteps = 2; q->sink = ap_text; q->user = &p->ctx;
    q = &p->paths[AP_PJSON]; step_key(&q->steps[0], "delta"); step_key(&q->steps[1], "partial_json");
    q->nsteps = 2; q->sink = ap_pjson; q->user = &p->ctx;
    q = &p->paths[AP_CBTYPE]; step_key(&q->steps[0], "content_block"); step_key(&q->steps[1], "type");
    q->nsteps = 2; q->sink = ap_cbtype; q->user = &p->ctx;
    q = &p->paths[AP_CBID];  step_key(&q->steps[0], "content_block"); step_key(&q->steps[1], "id");
    q->nsteps = 2; q->sink = ap_cbid; q->user = &p->ctx;
    q = &p->paths[AP_CBNAME]; step_key(&q->steps[0], "content_block"); step_key(&q->steps[1], "name");
    q->nsteps = 2; q->sink = ap_cbname; q->user = &p->ctx;
    q = &p->paths[AP_STOP];  step_key(&q->steps[0], "delta"); step_key(&q->steps[1], "stop_reason");
    q->nsteps = 2; q->sink = ap_stop; q->user = &p->ctx;
    q = &p->paths[AP_OUTTOK]; step_key(&q->steps[0], "usage"); step_key(&q->steps[1], "output_tokens");
    q->nsteps = 2; q->sink = ap_outtok; q->user = &p->ctx;
    q = &p->paths[AP_INTOK]; step_key(&q->steps[0], "message"); step_key(&q->steps[1], "usage");
    step_key(&q->steps[2], "input_tokens");
    q->nsteps = 3; q->sink = ap_intok; q->user = &p->ctx;
}

static void build_gemini_paths(ma_pstream *p)
{
    ma_route_path *q;
    q = &p->paths[GP_TEXT];
    step_key(&q->steps[0], "candidates"); step_any(&q->steps[1]);
    step_key(&q->steps[2], "content"); step_key(&q->steps[3], "parts");
    step_any(&q->steps[4]); step_key(&q->steps[5], "text");
    q->nsteps = 6; q->sink = gp_text; q->user = &p->ctx;
    q = &p->paths[GP_FNAME];
    step_key(&q->steps[0], "candidates"); step_any(&q->steps[1]);
    step_key(&q->steps[2], "content"); step_key(&q->steps[3], "parts");
    step_any(&q->steps[4]); step_key(&q->steps[5], "functionCall");
    step_key(&q->steps[6], "name");
    q->nsteps = 7; q->sink = gp_fname; q->user = &p->ctx;
    q = &p->paths[GP_FINISH];
    step_key(&q->steps[0], "candidates"); step_any(&q->steps[1]);
    step_key(&q->steps[2], "finishReason");
    q->nsteps = 3; q->sink = gp_finish; q->user = &p->ctx;
    q = &p->paths[GP_PTOK];
    step_key(&q->steps[0], "usageMetadata"); step_key(&q->steps[1], "promptTokenCount");
    q->nsteps = 2; q->sink = gp_ptok; q->user = &p->ctx;
    q = &p->paths[GP_CTOK];
    step_key(&q->steps[0], "usageMetadata"); step_key(&q->steps[1], "candidatesTokenCount");
    q->nsteps = 2; q->sink = gp_ctok; q->user = &p->ctx;
}

void ma_pstream_init(ma_pstream *p, uint8_t protocol,
                     uint8_t *line_buf, uint32_t line_cap, ma_agent *a)
{
    memset(p, 0, sizeof(*p));
    p->line_buf = line_buf;
    p->line_cap = line_cap;
    p->protocol = protocol;
    p->a = a;
    p->ctx.a = a;
    p->ctx.protocol = protocol;
    p->ctx.index = -1;
    {
        uint32_t i;
        for (i = 0; i < 8; i++) { p->ctx.tool_map[i] = -1; p->ctx.is_tool[i] = 0; }
    }
    memset(p->paths, 0, sizeof(p->paths));
    if (protocol == MA_PROTO_ANTHROPIC) build_anthropic_paths(p);
    else build_gemini_paths(p);
    ma_route_init(&p->route, p->paths, MA_PROV_PATHS);
    ma_json_init(&p->json, ma_route_sink_fn, &p->route);
}

void ma_pstream_reset(ma_pstream *p)
{
    p->line_len = 0;
    p->pend = 0;
    p->err = 0;
    p->ctx.type_len = p->ctx.dtype_len = p->ctx.cbtype_len = p->ctx.stop_len = 0;
    p->ctx.index = -1;
    p->ctx.tool_counter = 0;
    p->ctx.gem_tool_idx = 0;
    p->ctx.gem_fc_seen = 0;
    p->ctx.gem_fc_name_len = 0;
    p->ctx.gem_text_seen = 0;
    p->ctx.gem_finish_seen = 0;
    {
        uint32_t i;
        for (i = 0; i < 8; i++) { p->ctx.tool_map[i] = -1; p->ctx.is_tool[i] = 0; }
    }
    ma_json_reset(&p->json);
    ma_route_reset(&p->route);
}

/* Find a JSON object member's raw value within a bounded object. */
static int object_member(const uint8_t *b, uint32_t n, const char *key,
                         uint32_t *off, uint32_t *len, uint8_t *kind)
{
    uint32_t i = 0, kn = (uint32_t)strlen(key);
    while (i < n) {
        if (b[i] == '"' && i + kn + 2 <= n &&
            memcmp(b + i + 1, key, kn) == 0 && b[i + kn + 1] == '"') {
            i += kn + 2;
            while (i < n && (b[i] == ' ' || b[i] == '\t')) i++;
            if (i < n && b[i++] == ':') {
                while (i < n && (b[i] == ' ' || b[i] == '\t')) i++;
                if (i >= n) return -1;
                *kind = b[i] == '"' ? 1u : b[i] == '{' ? 2u : 0u;
                *off = i;
                if (*kind == 1) {
                    uint32_t s = ++i;
                    int esc = 0;
                    for (; i < n; i++) {
                        if (esc) esc = 0;
                        else if (b[i] == '\\') esc = 1;
                        else if (b[i] == '"') break;
                    }
                    if (i >= n) return -1;
                    *off = s;
                    *len = i - s;
                    return 0;
                }
                if (*kind == 2) {
                    uint32_t start = i, depth = 0;
                    int in_str = 0, esc = 0;
                    for (; i < n; i++) {
                        uint8_t c = b[i];
                        if (in_str) {
                            if (esc) esc = 0;
                            else if (c == '\\') esc = 1;
                            else if (c == '"') in_str = 0;
                        } else {
                            if (c == '"') in_str = 1;
                            else if (c == '{') depth++;
                            else if (c == '}' && --depth == 0) {
                                *len = i + 1 - start;
                                return 0;
                            }
                        }
                    }
                    return -1;
                }
                return -1;
            }
        }
        i++;
    }
    return -1;
}

static ma_status dispatch_gemini_tools(ma_pstream *p, const uint8_t *b, uint32_t n)
{
    uint32_t pos = 0;
    const uint32_t key_len = 14; /* "functionCall" */
    while (pos + key_len <= n) {
        uint32_t name_off, name_len, args_off, args_len, end;
        uint8_t kind;
        uint32_t ti;
        char id[16];
        uint32_t idn = 0, r = 0, v;
        char rev[10];
        if (b[pos] != '"' || memcmp(b + pos, "\"functionCall\"", key_len) != 0) {
            pos++;
            continue;
        }
        end = pos + key_len;
        while (end < n && (b[end] == ' ' || b[end] == '\t')) end++;
        if (end >= n || b[end++] != ':') { pos++; continue; }
        while (end < n && (b[end] == ' ' || b[end] == '\t')) end++;
        if (end >= n || b[end] != '{' || (uint32_t)p->ctx.gem_tool_idx >= MA_MAX_TOOL_CALLS)
            break;
        {
            uint32_t obj_len = n - end;
            uint32_t no, nl, ao, al;
            if (object_member(b + end, obj_len, "name", &no, &nl, &kind) != 0 ||
                kind != 1) break;
            if (object_member(b + end, obj_len, "args", &ao, &al, &kind) != 0 ||
                kind != 2) {
                static const uint8_t empty_args[] = "{}";
                ao = 0;
                al = sizeof(empty_args) - 1;
                name_off = end + no;
                name_len = nl;
                args_off = 0;
                (void)args_off;
                ti = (uint32_t)p->ctx.gem_tool_idx;
                v = ti;
                id[idn++] = 'c'; id[idn++] = 'a'; id[idn++] = 'l'; id[idn++] = 'l'; id[idn++] = '_';
                do { rev[r++] = (char)('0' + v % 10u); v /= 10u; } while (v);
                while (r) id[idn++] = rev[--r];
                ma_agent_on_tool_id(p->a, ti, (const uint8_t *)id, idn);
                ma_agent_on_tool_name(p->a, ti, b + name_off, name_len);
                ma_agent_on_tool_args(p->a, ti, empty_args, al);
                p->ctx.gem_tool_idx++;
            } else {
                name_off = end + no;
                name_len = nl;
                args_off = end + ao;
                args_len = al;
                ti = (uint32_t)p->ctx.gem_tool_idx;
                v = ti;
                id[idn++] = 'c'; id[idn++] = 'a'; id[idn++] = 'l'; id[idn++] = 'l'; id[idn++] = '_';
                do { rev[r++] = (char)('0' + v % 10u); v /= 10u; } while (v);
                while (r) id[idn++] = rev[--r];
                ma_agent_on_tool_id(p->a, ti, (const uint8_t *)id, idn);
                ma_agent_on_tool_name(p->a, ti, b + name_off, name_len);
                ma_agent_on_tool_args(p->a, ti, b + args_off, args_len);
                p->ctx.gem_tool_idx++;
            }
        }
        pos = end + 1;
    }
    return MA_OK;
}

/* dispatch one complete data line (no trailing LF/CR) */
static ma_status dispatch(ma_pstream *p, const uint8_t *b, uint32_t n)
{
    uint32_t vlen = n;
    if (vlen && b[vlen - 1] == '\r') vlen--;
    if (vlen == 0) return MA_OK;

    if (vlen == 6 && memcmp(b, "[DONE]", 6) == 0) {
        ma_agent_on_done(p->a);
        return MA_OK;
    }
    if (!ma_agent_event_room(p->a, vlen / MA_EVENT_PAYLOAD + 8))
        return MA_AGAIN;

    /* per-line transient state */
    p->ctx.index = -1;
    p->ctx.type_len = p->ctx.dtype_len = p->ctx.cbtype_len = 0;
    p->ctx.gem_fc_seen = 0;
    p->ctx.gem_fc_name_len = 0;
    p->ctx.gem_text_seen = 0;
    p->ctx.gem_finish_seen = 0;

    ma_json_reset(&p->json);
    ma_route_reset(&p->route);
    ma_json_feed(&p->json, b, vlen);
    if (ma_json_finish(&p->json) != MA_OK) {
        p->err = 1;
        ma_agent_on_error(p->a, MA_ERR_JSON);
        return MA_ERR_JSON;
    }

    if (p->protocol == MA_PROTO_GEMINI && p->ctx.gem_fc_seen) {
        ma_status gst = dispatch_gemini_tools(p, b, vlen);
        if (gst != MA_OK) return gst;
    }
    if (p->protocol == MA_PROTO_GEMINI && p->ctx.gem_finish_seen)
        ma_agent_on_done(p->a);
    return MA_OK;
}

/* Strip an optional "data:" prefix and dispatch; non-data lines ignored. */
static ma_status dispatch_sse_line(ma_pstream *p, const uint8_t *b, uint32_t n)
{
    if (n >= 5 && memcmp(b, "data:", 5) == 0) {
        uint32_t vo = 5;
        if (vo < n && b[vo] == ' ') vo++;
        return dispatch(p, b + vo, n - vo);
    }
    return MA_OK;   /* event: / comment / blank */
}

uint32_t ma_pstream_feed(ma_pstream *p, const uint8_t *data, uint32_t len)
{
    uint32_t pos = 0;
    if (p->err) return 0;
    while (pos < len) {
        const uint8_t *nl;
        uint32_t seg;
        if (p->pend) {
            ma_status st = dispatch_sse_line(p, p->line_buf, p->line_len);
            if (st == MA_AGAIN) return pos;
            if (st != MA_OK) return pos;
            p->pend = 0;
            p->line_len = 0;
        }
        nl = (const uint8_t *)memchr(data + pos, '\n', len - pos);
        if (nl) {
            seg = (uint32_t)(nl - (data + pos));
            if (p->line_len == 0) {
                /* whole line inside this feed: dispatch zero-copy */
                ma_status st = dispatch_sse_line(p, data + pos, seg);
                if (st == MA_AGAIN) return pos;
                if (st != MA_OK) return pos;
                pos += seg + 1;
                continue;
            }
            if (p->line_len + seg > p->line_cap) {
                p->err = 1; ma_agent_on_error(p->a, MA_ERR_OVERFLOW); return pos;
            }
            memcpy(p->line_buf + p->line_len, data + pos, seg);
            p->line_len += seg;
            pos += seg + 1;
            p->pend = 1;
        } else {
            seg = len - pos;
            if (p->line_len + seg > p->line_cap) {
                p->err = 1; ma_agent_on_error(p->a, MA_ERR_OVERFLOW); return pos;
            }
            memcpy(p->line_buf + p->line_len, data + pos, seg);
            p->line_len += seg;
            pos = len;
        }
    }
    if (p->pend) {
        ma_status st = dispatch_sse_line(p, p->line_buf, p->line_len);
        if (st == MA_OK) { p->pend = 0; p->line_len = 0; }
        else if (st != MA_AGAIN) return pos;
    }
    return pos;
}
