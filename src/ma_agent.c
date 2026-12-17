/* ma_agent.c - ReAct state machine, event ring, tool execution.
 * Sans-I/O: requests are pulled, responses are pushed. Zero malloc. */
#include "mini_agent.h"
#include <string.h>
#ifdef MA_ENABLE_PROVIDERS
#include "ma_prov.h"
#endif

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

/* --------------------- normalized response injection -------------------- */
/* Public typed entry points. The OpenAI SSE parser and the protocol adapters
 * (Anthropic / Gemini) both feed decoded deltas through these, so the core
 * state machine is provider-agnostic and there is no SSE re-parse overhead. */

void ma_agent_on_content(ma_agent *a, const uint8_t *d, uint32_t len)
{
    if (a->err) return;
    draft_append(a, a->draft.content, a->draft.content_cap,
                 &a->draft.content_len, d, len);
    if (!a->err && ma_agent_push_event(a, MA_EV_DELTA, 0, 0, d, len) != MA_OK)
        agent_fail(a, MA_ERR_FULL);
}

void ma_agent_on_reasoning(ma_agent *a, const uint8_t *d, uint32_t len)
{
    if (!a->err && ma_agent_push_event(a, MA_EV_THOUGHT, 0, 0, d, len) != MA_OK)
        agent_fail(a, MA_ERR_FULL);
}

void ma_agent_on_tool_id(ma_agent *a, uint32_t idx, const uint8_t *d, uint32_t len)
{
    if (a->err || idx >= MA_MAX_TOOL_CALLS) return;
    draft_append(a, a->draft.tc[idx].id, a->draft.tc[idx].id_cap,
                 &a->draft.tc[idx].id_len, d, len);
    if (a->draft.tc_count <= idx) a->draft.tc_count = (uint8_t)(idx + 1);
}

void ma_agent_on_tool_name(ma_agent *a, uint32_t idx, const uint8_t *d, uint32_t len)
{
    if (a->err || idx >= MA_MAX_TOOL_CALLS) return;
    draft_append(a, a->draft.tc[idx].name, a->draft.tc[idx].name_cap,
                 &a->draft.tc[idx].name_len, d, len);
    if (a->draft.tc_count <= idx) a->draft.tc_count = (uint8_t)(idx + 1);
}

void ma_agent_on_tool_args(ma_agent *a, uint32_t idx, const uint8_t *d, uint32_t len)
{
    if (a->err || idx >= MA_MAX_TOOL_CALLS) return;
    draft_append(a, a->draft.tc[idx].args, a->draft.tc[idx].args_cap,
                 &a->draft.tc[idx].args_len, d, len);
    if (a->draft.tc_count <= idx) a->draft.tc_count = (uint8_t)(idx + 1);
}

void ma_agent_on_finish(ma_agent *a, const uint8_t *d, uint32_t len)
{
    if (a->err) return;
    if (a->fin_len + len > sizeof(a->fin_buf)) { agent_fail(a, MA_ERR_PROTO); return; }
    memcpy(a->fin_buf + a->fin_len, d, len);
    a->fin_len = (uint8_t)(a->fin_len + len);
}

void ma_agent_on_prompt_tokens(ma_agent *a, int64_t v)  { a->prompt_tokens = v; }
void ma_agent_on_completion_tokens(ma_agent *a, int64_t v) { a->completion_tokens = v; }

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
        a->exec_idx = 0;
        a->exec_count = a->draft.tc_count;
        a->state = MA_STATE_EXEC_TOOLS;
    } else {
        ma_agent_push_event(a, MA_EV_DONE, 0, 0, a->fin_buf, a->fin_len);
        a->state = MA_STATE_IDLE;
        a->turns++;
    }
}

void ma_agent_on_done(ma_agent *a) { finalize_turn(a); }
void ma_agent_on_error(ma_agent *a, ma_status st) { agent_fail(a, st); }
bool ma_agent_event_room(ma_agent *a, uint32_t need)
{
    return a->event_cap - a->ev_count >= need;
}

/* trampolines adapting the typed API to the ma_sse_cb (void* user) shape */
static void t_content(void *u, const uint8_t *d, uint32_t n) { ma_agent_on_content((ma_agent *)u, d, n); }
static void t_reasoning(void *u, const uint8_t *d, uint32_t n) { ma_agent_on_reasoning((ma_agent *)u, d, n); }
static void t_tool_id(void *u, uint32_t i, const uint8_t *d, uint32_t n) { ma_agent_on_tool_id((ma_agent *)u, i, d, n); }
static void t_tool_name(void *u, uint32_t i, const uint8_t *d, uint32_t n) { ma_agent_on_tool_name((ma_agent *)u, i, d, n); }
static void t_tool_args(void *u, uint32_t i, const uint8_t *d, uint32_t n) { ma_agent_on_tool_args((ma_agent *)u, i, d, n); }
static void t_finish(void *u, const uint8_t *d, uint32_t n) { ma_agent_on_finish((ma_agent *)u, d, n); }
static void t_prompt(void *u, int64_t v) { ma_agent_on_prompt_tokens((ma_agent *)u, v); }
static void t_completion(void *u, int64_t v) { ma_agent_on_completion_tokens((ma_agent *)u, v); }
static void t_done(void *u) { ma_agent_on_done((ma_agent *)u); }
static void t_error(void *u, ma_status st) { ma_agent_on_error((ma_agent *)u, st); }

static const ma_sse_cb agent_sse_cb = {
    t_content, t_reasoning, t_tool_id, t_tool_name, t_tool_args,
    t_finish, t_prompt, t_completion, t_done, t_error, ev_room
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
    a->max_tokens = cfg->max_tokens > 0 ? cfg->max_tokens : 1024;
    a->tool_out = cfg->tool_out;
    a->tool_out_cap = cfg->tool_out_cap;
    a->events = cfg->events;
    a->event_cap = cfg->event_cap;
    ma_fifo_init(&a->req, cfg->req_buf, cfg->req_cap);
    ma_sse_init(&a->sse, cfg->line_buf, cfg->line_cap, &agent_sse_cb, a);
    a->protocol = cfg->protocol;
    a->prov = cfg->prov;
    if (a->protocol > MA_PROTO_GEMINI) return MA_ERR_INVAL;
#ifdef MA_ENABLE_PROVIDERS
    if (a->protocol != MA_PROTO_OPENAI) {
        if (!a->prov) return MA_ERR_INVAL;
        ma_pstream_init(a->prov, a->protocol, cfg->line_buf, cfg->line_cap, a);
    }
#else
    if (a->protocol != MA_PROTO_OPENAI) return MA_ERR_INVAL;
#endif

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
    ma_agent_cancel_tool(a);
    ma_ctx_clear(&a->ctx);
    ma_sse_reset(&a->sse);
#ifdef MA_ENABLE_PROVIDERS
    if (a->prov) ma_pstream_reset(a->prov);
#endif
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
    a->tool_active = 0;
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
#ifdef MA_ENABLE_PROVIDERS
    if (a->prov) ma_pstream_reset(a->prov);
#endif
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
#ifdef MA_ENABLE_PROVIDERS
    if (a->protocol != MA_PROTO_OPENAI && a->prov) {
        n = ma_pstream_feed(a->prov, data, len);
        a->bytes_in += n;
        return n;
    }
#endif
    n = ma_sse_feed(&a->sse, data, len);
    a->bytes_in += n;
    return n;
}

ma_state ma_agent_get_state(const ma_agent *a) { return (ma_state)a->state; }
ma_status ma_agent_get_error(const ma_agent *a) { return (ma_status)a->err; }

/* ------------------------------ the loop -------------------------------- */

static void finish_one_tool(ma_agent *a, ma_status st,
                            const uint8_t *result, uint32_t result_len)
{
    ma_msg *m = ma_ctx_find(&a->ctx, a->asst_seq);
    const ma_tc_ref *tc;
    if (!m) { agent_fail(a, MA_ERR_STATE); return; }
    tc = &m->tc[a->exec_idx];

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
    a->tool_active = 0;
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
#ifdef MA_ENABLE_PROVIDERS
        if (a->prov) ma_pstream_reset(a->prov);
#endif
        a->state = MA_STATE_BUILD_REQ;
    }
}

static void exec_one_tool(ma_agent *a)
{
    ma_msg *m = ma_ctx_find(&a->ctx, a->asst_seq);
    const ma_tc_ref *tc;
    const ma_tool_def *def;
    ma_tool_io io;
    ma_status st;
    uint8_t errbuf[192];
    uint32_t errlen = 0;

    if (!m) { agent_fail(a, MA_ERR_STATE); return; }
    tc = &m->tc[a->exec_idx];
    def = ma_tools_find(&a->tools, a->ctx.arena.buf + tc->name_off, tc->name_len);
    memset(&io, 0, sizeof(io));
    io.out = a->tool_out;
    io.out_cap = a->tool_out_cap;

    if (!def) {
        const char *msg = "unknown tool: ";
        errlen = (uint32_t)strlen(msg);
        memcpy(errbuf, msg, errlen);
        {
            uint32_t n = tc->name_len;
            if (n > sizeof(errbuf) - errlen) n = (uint32_t)sizeof(errbuf) - errlen;
            memcpy(errbuf + errlen, a->ctx.arena.buf + tc->name_off, n);
            errlen += n;
        }
        finish_one_tool(a, MA_ERR_TOOL, errbuf, errlen);
        return;
    }

    if (!a->tool_active && def->validate) {
        st = def->validate(def->user, a->ctx.arena.buf + tc->args_off,
                           tc->args_len, (char *)errbuf, sizeof(errbuf));
        if (st != MA_OK) {
            static const uint8_t prefix[] = "invalid arguments: ";
            uint32_t n = (uint32_t)strlen((const char *)errbuf);
            if (n > sizeof(errbuf) - sizeof(prefix)) n =
                (uint32_t)sizeof(errbuf) - (uint32_t)sizeof(prefix);
            memmove(errbuf + sizeof(prefix) - 1, errbuf, n);
            memcpy(errbuf, prefix, sizeof(prefix) - 1);
            finish_one_tool(a, st, errbuf, n + sizeof(prefix) - 1);
            return;
        }
    }

    if (!a->tool_active)
        ma_agent_push_event(a, MA_EV_TOOL_BEGIN, a->exec_idx, 0,
                            a->ctx.arena.buf + tc->name_off, tc->name_len);
    st = a->tool_active ? def->poll(def->user, &io) :
                          def->fn(def->user, a->ctx.arena.buf + tc->args_off,
                                  tc->args_len, &io);
    if (io.out_len > io.out_cap) { st = MA_ERR_OVERFLOW; io.out_len = io.out_cap; }
    if (st == MA_AGAIN) {
        if (!def->poll) {
            finish_one_tool(a, MA_ERR_STATE,
                            (const uint8_t *)"tool returned again without poll callback",
                            43);
            return;
        }
        a->tool_active = 1;
        if (io.out_len)
            ma_agent_push_event(a, MA_EV_TOOL_PROGRESS, a->exec_idx,
                                io.exit_code, io.out, io.out_len);
        return;
    }
    if (st == MA_OK) {
        finish_one_tool(a, MA_OK, io.out, io.out_len);
        return;
    }
    errlen = (uint32_t)strlen("tool error: ");
    memcpy(errbuf, "tool error: ", errlen);
    {
        uint32_t n = (uint32_t)strlen(ma_status_str(st));
        if (n > sizeof(errbuf) - errlen) n = (uint32_t)sizeof(errbuf) - errlen;
        memcpy(errbuf + errlen, ma_status_str(st), n);
        errlen += n;
    }
    if (io.out_len) {
        uint32_t n = io.out_len;
        if (n > sizeof(errbuf) - errlen) n = (uint32_t)sizeof(errbuf) - errlen;
        if (n) { errbuf[errlen++] = ':'; if (n > 1) n--; }
        if (n) { memcpy(errbuf + errlen, io.out, n); errlen += n; }
    }
    finish_one_tool(a, st, errbuf, errlen);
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

void ma_agent_cancel_tool(ma_agent *a)
{
    ma_msg *m;
    const ma_tc_ref *tc;
    const ma_tool_def *def;
    if (!a || a->state != MA_STATE_EXEC_TOOLS || !a->tool_active) return;
    m = ma_ctx_find(&a->ctx, a->asst_seq);
    if (!m || a->exec_idx >= m->tc_count) return;
    tc = &m->tc[a->exec_idx];
    def = ma_tools_find(&a->tools, a->ctx.arena.buf + tc->name_off, tc->name_len);
    if (def && def->cancel) def->cancel(def->user);
    a->tool_active = 0;
}
