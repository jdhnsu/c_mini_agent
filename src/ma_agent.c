/* ma_agent.c - ReAct state machine, event ring, tool execution.
 * Sans-I/O: requests are pulled, responses are pushed. Zero malloc. */
#include "mini_agent.h"
#include <string.h>

/* ------------------------------ event ring ------------------------------ */

ma_status ma_agent_push_event(ma_agent *a, uint8_t kind, uint8_t tool_idx,
                              int32_t code, const uint8_t *data, uint32_t len)
{
    uint32_t need = len ? (len + MA_EVENT_PAYLOAD - 1) / MA_EVENT_PAYLOAD : 1;
    uint32_t off = 0;
    if (a->ev_count + need > a->event_cap) return MA_ERR_FULL;
    do {
        uint32_t idx = a->ev_head + a->ev_count;
        ma_event *ev;
        uint32_t n = len - off;
        if (idx >= a->event_cap) idx -= a->event_cap;
        ev = &a->events[idx];
        if (n > MA_EVENT_PAYLOAD) n = MA_EVENT_PAYLOAD;
        ev->kind = kind;
        ev->tool_idx = tool_idx;
        ev->code = code;
        ev->len = (uint16_t)n;
        if (n) memcpy(ev->data, data + off, n);
        off += n;
        a->ev_count++;
    } while (off < len);
    return MA_OK;
}

bool ma_agent_poll_event(ma_agent *a, ma_event *out)
{
    if (a->ev_count == 0) return false;
    *out = a->events[a->ev_head];
    a->ev_head++;
    if (a->ev_head >= a->event_cap) a->ev_head -= a->event_cap;
    a->ev_count--;
    return true;
}

static bool ev_room(void *user, uint32_t need)
{
    ma_agent *a = (ma_agent *)user;
    return a->event_cap - a->ev_count >= need;
}

/* ------------------------------ fatal errors ---------------------------- */

static void agent_fail(ma_agent *a, ma_status st)
{
    if (a->err) return;
    a->err = (uint8_t)st;
    a->state = MA_STATE_ERROR;
    ma_agent_push_event(a, MA_EV_ERROR, 0, (int32_t)st, NULL, 0); /* best effort */
}

/* ------------------------------ draft append ---------------------------- */

static void draft_append(ma_agent *a, uint8_t *buf, uint32_t cap,
                         uint32_t *len, const uint8_t *d, uint32_t n)
{
    if (*len + n > cap) { agent_fail(a, MA_ERR_OVERFLOW); return; }
    memcpy(buf + *len, d, n);
    *len += n;
}

/* ------------------------------ SSE callbacks --------------------------- */

static void cb_content(void *user, const uint8_t *d, uint32_t len)
{
    ma_agent *a = (ma_agent *)user;
    if (a->err) return;
    draft_append(a, a->draft.content, a->draft.content_cap,
                 &a->draft.content_len, d, len);
    if (!a->err && ma_agent_push_event(a, MA_EV_DELTA, 0, 0, d, len) != MA_OK)
        agent_fail(a, MA_ERR_FULL);
}

static void cb_tool_id(void *user, uint32_t idx, const uint8_t *d, uint32_t len)
{
    ma_agent *a = (ma_agent *)user;
    if (a->err || idx >= MA_MAX_TOOL_CALLS) return;
    draft_append(a, a->draft.tc[idx].id, a->draft.tc[idx].id_cap,
                 &a->draft.tc[idx].id_len, d, len);
    if (a->draft.tc_count <= idx) a->draft.tc_count = (uint8_t)(idx + 1);
}

static void cb_tool_name(void *user, uint32_t idx, const uint8_t *d, uint32_t len)
{
    ma_agent *a = (ma_agent *)user;
    if (a->err || idx >= MA_MAX_TOOL_CALLS) return;
    draft_append(a, a->draft.tc[idx].name, a->draft.tc[idx].name_cap,
                 &a->draft.tc[idx].name_len, d, len);
    if (a->draft.tc_count <= idx) a->draft.tc_count = (uint8_t)(idx + 1);
}

static void cb_tool_args(void *user, uint32_t idx, const uint8_t *d, uint32_t len)
{
    ma_agent *a = (ma_agent *)user;
    if (a->err || idx >= MA_MAX_TOOL_CALLS) return;
    draft_append(a, a->draft.tc[idx].args, a->draft.tc[idx].args_cap,
                 &a->draft.tc[idx].args_len, d, len);
    if (a->draft.tc_count <= idx) a->draft.tc_count = (uint8_t)(idx + 1);
}

static void cb_finish(void *user, const uint8_t *d, uint32_t len)
{
    ma_agent *a = (ma_agent *)user;
    if (a->err) return;
    if (a->fin_len + len > sizeof(a->fin_buf)) { agent_fail(a, MA_ERR_PROTO); return; }
    memcpy(a->fin_buf + a->fin_len, d, len);
    a->fin_len = (uint8_t)(a->fin_len + len);
}

static void cb_prompt(void *user, int64_t v)
{
    ((ma_agent *)user)->prompt_tokens = v;
}

static void cb_completion(void *user, int64_t v)
{
    ((ma_agent *)user)->completion_tokens = v;
}

static void finalize_turn(ma_agent *a)
{
    if (a->finalized || a->err) return;

    if (a->draft.content_len || a->draft.tc_count) {
        ma_status st;
        uint8_t i;
        for (i = 0; i < a->draft.tc_count; i++) {
            if (a->draft.tc[i].name_len == 0) { agent_fail(a, MA_ERR_PROTO); return; }
        }
        st = ma_ctx_add_assistant(&a->ctx, &a->draft);
        if (st != MA_OK) { agent_fail(a, st); return; }
        a->asst_seq = a->ctx.next_seq - 1;
    }
    a->finalized = 1;

    if (a->draft.tc_count) {
        uint8_t i;
        a->exec_idx = 0;
        a->exec_count = a->draft.tc_count;
        a->state = MA_STATE_EXEC_TOOLS;
        for (i = 0; i < a->exec_count; i++) {
            if (ma_agent_push_event(a, MA_EV_TOOL_BEGIN, i, 0,
                                    a->draft.tc[i].name,
                                    a->draft.tc[i].name_len) != MA_OK) {
                agent_fail(a, MA_ERR_FULL);
                return;
            }
        }
    } else {
        ma_agent_push_event(a, MA_EV_DONE, 0, 0, a->fin_buf, a->fin_len);
        a->state = MA_STATE_IDLE;
        a->turns++;
    }
}

static void cb_done(void *user)
{
    finalize_turn((ma_agent *)user);
}

static void cb_error(void *user, ma_status st)
{
    agent_fail((ma_agent *)user, st);
}

static const ma_sse_cb agent_sse_cb = {
    cb_content, cb_tool_id, cb_tool_name, cb_tool_args,
    cb_finish, cb_prompt, cb_completion, cb_done, cb_error, ev_room
};

/* ------------------------------ init / reset ---------------------------- */

ma_status ma_agent_init(ma_agent *a, const ma_agent_cfg *cfg)
{
    uint32_t half, per, i;

    if (!a || !cfg || !cfg->model ||
        !cfg->msg_slots || cfg->max_msgs < 4 ||
        !cfg->text_buf || cfg->text_cap < 256 ||
        !cfg->req_buf || cfg->req_cap < 256 ||
        !cfg->line_buf || cfg->line_cap < 256 ||
        !cfg->draft_buf || cfg->draft_cap < 2048 ||
        !cfg->events || cfg->event_cap < 16 ||
        cfg->event_cap < cfg->line_cap / MA_EVENT_PAYLOAD + 8 ||
        !cfg->tool_out || cfg->tool_out_cap < 64 ||
        (cfg->tool_count && !cfg->tools))
        return MA_ERR_INVAL;

    memset(a, 0, sizeof(*a));
    ma_ctx_init(&a->ctx, cfg->msg_slots, cfg->max_msgs,
                cfg->text_buf, cfg->text_cap,
                cfg->system_prompt, cfg->system_len);
    a->tools.defs = cfg->tools;
    a->tools.count = cfg->tool_count;
    a->model = cfg->model;
    a->tool_out = cfg->tool_out;
    a->tool_out_cap = cfg->tool_out_cap;
    a->events = cfg->events;
    a->event_cap = cfg->event_cap;
    ma_fifo_init(&a->req, cfg->req_buf, cfg->req_cap);
    ma_sse_init(&a->sse, cfg->line_buf, cfg->line_cap, &agent_sse_cb, a);

    /* carve draft staging: 50% content, 4 slots x (id 64 + name 64 + args) */
    half = cfg->draft_cap / 2;
    per = (cfg->draft_cap - half) / MA_MAX_TOOL_CALLS;
    if (per < 160) return MA_ERR_INVAL;
    a->draft.content = cfg->draft_buf;
    a->draft.content_cap = half;
    for (i = 0; i < MA_MAX_TOOL_CALLS; i++) {
        uint8_t *base = cfg->draft_buf + half + i * per;
        a->draft.tc[i].id = base;        a->draft.tc[i].id_cap = 64;
        a->draft.tc[i].name = base + 64; a->draft.tc[i].name_cap = 64;
        a->draft.tc[i].args = base + 128; a->draft.tc[i].args_cap = per - 128;
    }
    a->state = MA_STATE_IDLE;
    return MA_OK;
}

void ma_agent_reset(ma_agent *a)
{
    ma_ctx_clear(&a->ctx);
    ma_sse_reset(&a->sse);
    a->req.rd = 0;
    a->req.count = 0;
    a->draft.content_len = 0;
    a->draft.tc_count = 0;
    {
        uint8_t i;
        for (i = 0; i < MA_MAX_TOOL_CALLS; i++) {
            a->draft.tc[i].id_len = 0;
            a->draft.tc[i].name_len = 0;
            a->draft.tc[i].args_len = 0;
        }
    }
    memset(&a->b, 0, sizeof(a->b));
    a->ev_head = 0; a->ev_count = 0;
    a->state = MA_STATE_IDLE;
    a->err = 0;
    a->finalized = 0;
    a->fin_len = 0;
    a->exec_idx = 0; a->exec_count = 0;
    a->turns = 0; a->tool_runs = 0;
    a->bytes_in = 0; a->bytes_out = 0;
    a->prompt_tokens = 0; a->completion_tokens = 0;
}

/* ------------------------------ input / output -------------------------- */

ma_status ma_agent_user(ma_agent *a, const uint8_t *text, uint32_t len)
{
    ma_status st;
    if (a->err) return a->err;
    if (a->state != MA_STATE_IDLE) return MA_ERR_BUSY;
    if (!text || len == 0) return MA_ERR_INVAL;
    if (!ma_utf8_valid(text, len)) return MA_ERR_UTF8;
    st = ma_ctx_add_user(&a->ctx, text, len);
    if (st != MA_OK) return st;
    a->turn_seq = a->ctx.next_seq - 1;
    a->finalized = 0;
    a->fin_len = 0;
    a->draft.content_len = 0;
    a->draft.tc_count = 0;
    {
        uint8_t i;
        for (i = 0; i < MA_MAX_TOOL_CALLS; i++) {
            a->draft.tc[i].id_len = 0;
            a->draft.tc[i].name_len = 0;
            a->draft.tc[i].args_len = 0;
        }
    }
    memset(&a->b, 0, sizeof(a->b));
    a->req.rd = 0; a->req.count = 0;
    ma_sse_reset(&a->sse);
    a->state = MA_STATE_BUILD_REQ;
    return MA_OK;
}

uint32_t ma_agent_read_request(ma_agent *a, uint8_t *dst, uint32_t cap)
{
    uint32_t n = ma_fifo_read(&a->req, dst, cap);
    a->bytes_out += n;
    return n;
}

uint32_t ma_agent_request_pending(const ma_agent *a)
{
    return ma_fifo_count(&a->req);
}

uint32_t ma_agent_feed_response(ma_agent *a, const uint8_t *data, uint32_t len)
{
    uint32_t n;
    if (a->state != MA_STATE_AWAIT_RESP || a->err) return 0;
    n = ma_sse_feed(&a->sse, data, len);
    a->bytes_in += n;
    return n;
}

ma_state ma_agent_get_state(const ma_agent *a) { return (ma_state)a->state; }
ma_status ma_agent_get_error(const ma_agent *a) { return (ma_status)a->err; }

/* ------------------------------ the loop -------------------------------- */

static void exec_one_tool(ma_agent *a)
{
    ma_msg *m = ma_ctx_find(&a->ctx, a->asst_seq);
    const ma_tc_ref *tc;
    const ma_tool_def *def;
    const uint8_t *result;
    uint32_t result_len;
    ma_status st = MA_OK;
    ma_tool_io io;
    uint8_t errbuf[48];

    if (!m) { agent_fail(a, MA_ERR_STATE); return; }
    tc = &m->tc[a->exec_idx];
    def = ma_tools_find(&a->tools, a->ctx.arena.buf + tc->name_off, tc->name_len);

    io.out = a->tool_out;
    io.out_cap = a->tool_out_cap;
    io.out_len = 0;
    if (def) {
        st = def->fn(def->user, a->ctx.arena.buf + tc->args_off, tc->args_len, &io);
        if (st == MA_OK && io.out_len > a->tool_out_cap) st = MA_ERR_OVERFLOW;
    } else {
        st = MA_ERR_TOOL;
    }

    if (st == MA_OK) {
        result = a->tool_out;
        result_len = io.out_len;
    } else {
        /* feed the failure back to the model so it can recover (ReAct) */
        const char *msg = def ? "tool error: " : "unknown tool: ";
        uint32_t n = (uint32_t)strlen(msg);
        uint32_t sn = (uint32_t)strlen(ma_status_str(st));
        if (n + sn > sizeof(errbuf)) sn = sizeof(errbuf) - n;
        memcpy(errbuf, msg, n);
        memcpy(errbuf + n, ma_status_str(st), sn);
        result = errbuf;
        result_len = n + sn;
    }

    if (ma_ctx_add_tool_result(&a->ctx, a->ctx.arena.buf + tc->id_off,
                               tc->id_len, result, result_len) != MA_OK) {
        agent_fail(a, MA_ERR_FULL);
        return;
    }
    ma_agent_push_event(a, MA_EV_TOOL_END, a->exec_idx,
                        st == MA_OK ? (int32_t)result_len : -(int32_t)st,
                        a->ctx.arena.buf + tc->name_off, tc->name_len);
    a->tool_runs++;
    a->exec_idx++;
    if (a->exec_idx == a->exec_count) {
        uint8_t i;
        memset(&a->b, 0, sizeof(a->b));
        a->req.rd = 0; a->req.count = 0;
        /* fresh assembly area for the next response of this turn */
        a->draft.content_len = 0;
        a->draft.tc_count = 0;
        for (i = 0; i < MA_MAX_TOOL_CALLS; i++) {
            a->draft.tc[i].id_len = 0;
            a->draft.tc[i].name_len = 0;
            a->draft.tc[i].args_len = 0;
        }
        a->fin_len = 0;
        a->finalized = 0;
        ma_sse_reset(&a->sse);
        a->state = MA_STATE_BUILD_REQ;
    }
}

ma_status ma_agent_step(ma_agent *a)
{
    if (a->err) return a->err;
    switch (a->state) {
    case MA_STATE_BUILD_REQ: {
        ma_status st = ma_req_build(a);
        if (st == MA_OK) { a->state = MA_STATE_AWAIT_RESP; return MA_OK; }
        return st;                       /* MA_AGAIN: drain fifo, call again */
    }
    case MA_STATE_EXEC_TOOLS:
        if (a->event_cap - a->ev_count < 1) return MA_AGAIN;
        exec_one_tool(a);
        return a->err ? (ma_status)a->err : MA_OK;
    default:
        return MA_OK;
    }
}
