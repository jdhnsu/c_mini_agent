/* ma_sse.c - SSE line framing + chunk routing. No malloc, no recursion. */
#include "ma_sse.h"
#include "ma_fast.h"
#include <string.h>

/* ---- path sinks (user = ma_sse*) ---- */

static void sink_content(void *user, const ma_json_event *ev)
{
    ma_sse *s = (ma_sse *)user;
    if (ev->type == MA_JEV_STR_DATA && ev->len)
        s->cb->on_content(s->user, ev->data, ev->len);
}

static void sink_reasoning(void *user, const ma_json_event *ev)
{
    ma_sse *s = (ma_sse *)user;
    if (ev->type == MA_JEV_STR_DATA && ev->len && s->cb->on_reasoning)
        s->cb->on_reasoning(s->user, ev->data, ev->len);
}

static void sink_tc_index(void *user, const ma_json_event *ev)
{
    ma_sse *s = (ma_sse *)user;
    if (ev->type != MA_JEV_NUMBER || !(ev->flags & MA_JF_INT) ||
        ev->i64 < 0 || ev->i64 >= MA_MAX_TOOL_CALLS) {
        s->bad = 1;
        return;
    }
    s->cur_tc = (int32_t)ev->i64;
}

static void sink_tc_id(void *user, const ma_json_event *ev)
{
    ma_sse *s = (ma_sse *)user;
    if (ev->type == MA_JEV_STR_DATA && ev->len)
        s->cb->on_tool_id(s->user, (uint32_t)s->cur_tc, ev->data, ev->len);
}

static void sink_tc_name(void *user, const ma_json_event *ev)
{
    ma_sse *s = (ma_sse *)user;
    if (ev->type == MA_JEV_STR_DATA && ev->len)
        s->cb->on_tool_name(s->user, (uint32_t)s->cur_tc, ev->data, ev->len);
}

static void sink_tc_args(void *user, const ma_json_event *ev)
{
    ma_sse *s = (ma_sse *)user;
    if (ev->type == MA_JEV_STR_DATA && ev->len)
        s->cb->on_tool_args(s->user, (uint32_t)s->cur_tc, ev->data, ev->len);
}

static void sink_finish(void *user, const ma_json_event *ev)
{
    ma_sse *s = (ma_sse *)user;
    if (ev->type == MA_JEV_STR_DATA && ev->len)
        s->cb->on_finish(s->user, ev->data, ev->len);
    /* NULL finish_reason (mid-stream chunks) is ignored */
}

static void sink_usage_in(void *user, const ma_json_event *ev)
{
    ma_sse *s = (ma_sse *)user;
    if (ev->type == MA_JEV_NUMBER && (ev->flags & MA_JF_INT))
        s->cb->on_prompt_tokens(s->user, ev->i64);
}

static void sink_usage_out(void *user, const ma_json_event *ev)
{
    ma_sse *s = (ma_sse *)user;
    if (ev->type == MA_JEV_NUMBER && (ev->flags & MA_JF_INT))
        s->cb->on_completion_tokens(s->user, ev->i64);
}

/* ---- path table construction ---- */

static void step_key(ma_route_step *st, const char *k)
{
    uint32_t n = (uint32_t)strlen(k);
    st->kind = MA_RS_KEY;
    st->klen = (uint8_t)n;
    st->hash = ma_fnv1a(k, n);
    st->index = 0;
}

static void step_any(ma_route_step *st)
{
    st->kind = MA_RS_ANY_INDEX;
    st->klen = 0; st->hash = 0; st->index = 0;
}

static void path_set(ma_route_path *p, uint8_t n, ma_route_sink sink, void *user)
{
    p->nsteps = n;
    p->sink = sink;
    p->user = user;
}

static void build_paths(ma_sse *s)
{
    ma_route_path *p;
    /* choices.*.delta.content */
    p = &s->paths[MA_SP_CONTENT];
    step_key(&p->steps[0], "choices"); step_any(&p->steps[1]);
    step_key(&p->steps[2], "delta");   step_key(&p->steps[3], "content");
    path_set(p, 4, sink_content, s);
    p = &s->paths[MA_SP_REASONING];
    step_key(&p->steps[0], "choices"); step_any(&p->steps[1]);
    step_key(&p->steps[2], "delta"); step_key(&p->steps[3], "reasoning_content");
    path_set(p, 4, sink_reasoning, s);
    /* choices.*.delta.tool_calls.*.index */
    p = &s->paths[MA_SP_TC_INDEX];
    step_key(&p->steps[0], "choices"); step_any(&p->steps[1]);
    step_key(&p->steps[2], "delta");   step_key(&p->steps[3], "tool_calls");
    step_any(&p->steps[4]);            step_key(&p->steps[5], "index");
    path_set(p, 6, sink_tc_index, s);
    /* ...tool_calls.*.id */
    p = &s->paths[MA_SP_TC_ID];
    p->steps[0] = s->paths[MA_SP_TC_INDEX].steps[0];
    p->steps[1] = s->paths[MA_SP_TC_INDEX].steps[1];
    p->steps[2] = s->paths[MA_SP_TC_INDEX].steps[2];
    p->steps[3] = s->paths[MA_SP_TC_INDEX].steps[3];
    p->steps[4] = s->paths[MA_SP_TC_INDEX].steps[4];
    step_key(&p->steps[5], "id");
    path_set(p, 6, sink_tc_id, s);
    /* ...tool_calls.*.function.name */
    p = &s->paths[MA_SP_TC_NAME];
    memcpy(p->steps, s->paths[MA_SP_TC_ID].steps, 5 * sizeof(ma_route_step));
    step_key(&p->steps[5], "function"); step_key(&p->steps[6], "name");
    path_set(p, 7, sink_tc_name, s);
    /* ...tool_calls.*.function.arguments */
    p = &s->paths[MA_SP_TC_ARGS];
    memcpy(p->steps, s->paths[MA_SP_TC_NAME].steps, 6 * sizeof(ma_route_step));
    step_key(&p->steps[6], "arguments");
    path_set(p, 7, sink_tc_args, s);
    /* choices.*.finish_reason */
    p = &s->paths[MA_SP_FINISH];
    step_key(&p->steps[0], "choices"); step_any(&p->steps[1]);
    step_key(&p->steps[2], "finish_reason");
    path_set(p, 3, sink_finish, s);
    /* usage.prompt_tokens / usage.completion_tokens */
    p = &s->paths[MA_SP_USAGE_IN];
    step_key(&p->steps[0], "usage"); step_key(&p->steps[1], "prompt_tokens");
    path_set(p, 2, sink_usage_in, s);
    p = &s->paths[MA_SP_USAGE_OUT];
    step_key(&p->steps[0], "usage"); step_key(&p->steps[1], "completion_tokens");
    path_set(p, 2, sink_usage_out, s);
}

void ma_sse_init(ma_sse *s, uint8_t *line_buf, uint32_t line_cap,
                 const ma_sse_cb *cb, void *user)
{
    memset(s, 0, sizeof(*s));
    s->line_buf = line_buf;
    s->line_cap = line_cap;
    s->cb = cb;
    s->user = user;
    build_paths(s);
    ma_route_init(&s->route, s->paths, MA_SP_COUNT);
    ma_json_init(&s->json, ma_route_sink_fn, &s->route);
}

void ma_sse_reset(ma_sse *s)
{
    s->line_len = 0;
    s->pend = 0;
    s->err = 0;
    s->bad = 0;
    s->cur_tc = 0;
    ma_json_reset(&s->json);
    ma_route_reset(&s->route);
}

static bool has_room(ma_sse *s, uint32_t need)
{
    return !s->cb->room || s->cb->room(s->user, need);
}

static void chunk_error(ma_sse *s, ma_status st)
{
    s->err = 1;
    if (s->cb->on_error) s->cb->on_error(s->user, st);
}

/* Dispatch one complete line (without trailing LF/CR). */
static ma_status dispatch_line(ma_sse *s, const uint8_t *b, uint32_t n)
{
    uint32_t i, voff, vlen;

    if (n && b[n - 1] == (uint8_t)'\r') n--;
    if (n == 0) return MA_OK;                    /* event boundary */
    if (b[0] == (uint8_t)':') return MA_OK;      /* comment        */

    for (i = 0; i < n; i++) if (b[i] == (uint8_t)':') break;
    if (i == n) return MA_OK;                    /* field-only line: ignore */
    if (i != 4 || memcmp(b, "data", 4) != 0) return MA_OK; /* other fields */

    voff = i + 1;
    if (voff < n && b[voff] == (uint8_t)' ') voff++;
    vlen = n - voff;
    if (vlen == 0) return MA_OK;
    if (vlen > s->line_cap) {
        chunk_error(s, MA_ERR_OVERFLOW);
        return MA_ERR_OVERFLOW;
    }

    if (vlen == 6 && memcmp(b + voff, "[DONE]", 6) == 0) {
        if (!has_room(s, 2)) return MA_AGAIN;
        s->cb->on_done(s->user);
        return MA_OK;
    }

    /* worst-case events for this chunk: content fragments + tool/finish/etc */
    if (!has_room(s, vlen / MA_EVENT_PAYLOAD + 8)) return MA_AGAIN;

    s->cur_tc = 0;
    /* hot path: dedicated schema-directed extractor; generic fallback */
    {
        int fr = ma_fast_chunk(b + voff, vlen, s->cb, s->user, &s->cur_tc);
        if (fr == 0) return MA_OK;
        if (fr == -2) { chunk_error(s, MA_ERR_JSON); return MA_ERR_JSON; }
    }

    ma_json_reset(&s->json);
    ma_route_reset(&s->route);
    s->cur_tc = 0;
    s->bad = 0;
    ma_json_feed(&s->json, b + voff, vlen);
    if (ma_json_finish(&s->json) != MA_OK || s->bad) {
        chunk_error(s, s->bad ? MA_ERR_PROTO : MA_ERR_JSON);
        return MA_ERR_JSON;
    }
    return MA_OK;
}

uint32_t ma_sse_feed(ma_sse *s, const uint8_t *data, uint32_t len)
{
    uint32_t pos = 0;

    if (s->err) return 0;

    while (pos < len) {
        const uint8_t *nl;
        uint32_t seg;
        if (s->pend) {
            ma_status st = dispatch_line(s, s->line_buf, s->line_len);
            if (st == MA_AGAIN) return pos;      /* backpressure pause */
            if (st != MA_OK) return pos;         /* sticky error set   */
            s->pend = 0;
            s->line_len = 0;
        }
        nl = (const uint8_t *)memchr(data + pos, '\n', len - pos);
        if (nl) {
            seg = (uint32_t)(nl - (data + pos));
            if (s->line_len == 0) {
                /* whole line inside this feed: dispatch zero-copy */
                ma_status st = dispatch_line(s, data + pos, seg);
                if (st == MA_AGAIN) return pos;
                if (st != MA_OK) return pos;
                pos += seg + 1;
                continue;
            }
            if (s->line_len + seg > s->line_cap) {
                chunk_error(s, MA_ERR_OVERFLOW);
                return pos;
            }
            memcpy(s->line_buf + s->line_len, data + pos, seg);
            s->line_len += seg;
            pos += seg + 1;
            s->pend = 1;
        } else {
            seg = len - pos;
            if (s->line_len + seg > s->line_cap) {
                chunk_error(s, MA_ERR_OVERFLOW);
                return pos;
            }
            memcpy(s->line_buf + s->line_len, data + pos, seg);
            s->line_len += seg;
            pos = len;
        }
    }
    if (s->pend) {
        ma_status st = dispatch_line(s, s->line_buf, s->line_len);
        if (st == MA_OK) { s->pend = 0; s->line_len = 0; }
        else if (st != MA_AGAIN) return pos;
    }
    return pos;
}
