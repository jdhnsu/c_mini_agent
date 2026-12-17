/*
 * mini_agent.h - platform-independent Sans-I/O agent core (pure C99).
 *
 * ============================ INTERACTION MODEL ============================
 * The core never touches the network. The platform drives it with:
 *
 *   ma_agent_user()          INPUT : start a turn with user text (UTF-8)
 *   ma_agent_step()          LOOP  : advance state machine (non-blocking)
 *   ma_agent_read_request()  OUTPUT: pull request-body bytes (HTTP POST body)
 *   ma_agent_feed_response() INPUT : push SSE response bytes (any chunking)
 *   ma_agent_poll_event()    OUTPUT: drain UI/logic events
 *
 * Typical platform loop:
 *   while (running) {
 *     ma_agent_step(&a);
 *     n = ma_agent_read_request(&a, buf, sizeof buf);
 *     if (n) http_send(buf, n);                    // state tells you when done
 *     n = http_recv_nonblock(buf, sizeof buf);
 *     if (n) ma_agent_feed_response(&a, buf, n);
 *     while (ma_agent_poll_event(&a, &ev)) handle(ev);
 *   }
 *
 * Request boundary: while state == MA_STATE_BUILD_REQ the body is still being
 * generated; when state becomes MA_STATE_AWAIT_RESP and ma_fifo drains to 0
 * (read_request returns 0), the request body is complete. One request per
 * BUILD_REQ->AWAIT_RESP cycle; tool rounds repeat the cycle automatically.
 *
 * ============================ RED LINES ====================================
 *  - zero malloc in core; ALL buffers injected via ma_agent_cfg
 *  - no global mutable state; every instance is fully reentrant
 *  - no large stack arrays; scratch comes from injected pools
 *  - fixed-width integers; bytes handled as unsigned char
 *  - core includes only <stdint.h> <stddef.h> <stdbool.h> <string.h>
 *
 * ============================ STATE MACHINE ================================
 *   IDLE --user()--> BUILD_REQ --step()--> AWAIT_RESP
 *   AWAIT_RESP --feed(stop)--> IDLE            (DONE event)
 *   AWAIT_RESP --feed(tool_calls)--> EXEC_TOOLS --step()--> BUILD_REQ ...
 *   any --fatal--> ERROR (sticky; ma_agent_reset() to recover)
 */
#ifndef MINI_AGENT_H
#define MINI_AGENT_H

#include "ma_common.h"
#include "ma_buf.h"
#include "ma_ctx.h"
#include "ma_tools.h"
#include "ma_sse.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MA_STATE_IDLE = 0,
    MA_STATE_BUILD_REQ,
    MA_STATE_AWAIT_RESP,
    MA_STATE_EXEC_TOOLS,
    MA_STATE_ERROR
} ma_state;

/* ------------------------------- OUTPUT: events ---------------------------
 * Fixed-size ring slots; payloads > MA_EVENT_PAYLOAD split into several
 * DELTA events. Platform MUST drain promptly; the SSE layer applies
 * backpressure (pauses feed) when the ring is nearly full.
 *   DELTA      : data = assistant content fragment (UTF-8)
 *   TOOL_BEGIN : data = tool name, tool_idx = call index
 *   TOOL_END   : data = tool name, code = result bytes, or -ma_status on fail
 *   DONE       : data = finish reason ("stop"/"tool_calls"/""), turn over
 *   ERROR      : code = ma_status, turn aborted
 */
typedef enum {
    MA_EV_DELTA = 1, MA_EV_THOUGHT, MA_EV_TOOL_BEGIN, MA_EV_TOOL_PROGRESS,
    MA_EV_TOOL_END, MA_EV_DONE, MA_EV_ERROR
} ma_evkind;

typedef struct {
    uint8_t  kind;                   /* ma_evkind                        */
    uint8_t  tool_idx;               /* 0..MA_MAX_TOOL_CALLS-1           */
    uint16_t len;                    /* 0..MA_EVENT_PAYLOAD              */
    int32_t  code;
    uint8_t  data[MA_EVENT_PAYLOAD];
} ma_event;

/* ------------------------------- INPUT: config ----------------------------
 * Every pointer must remain valid for the agent's lifetime. rodata strings
 * (system prompt, model, tool defs) should live in Flash on MCUs.
 *
 * Sizing constraints (init validates):
 *   max_msgs   >= 4            slot array, sizeof(ma_msg) each (~128B)
 *   text_cap   >= 256          conversation arena; sliding-window budget
 *   req_cap    >= 256          request FIFO; larger = fewer step() rounds
 *   line_cap   >= 256          one SSE data line must fit (streaming chunks)
 *   draft_cap  >= 2048         one assistant response staging, carved as:
 *                              content 50%, 4 tool slots x (id 64 + name 64
 *                              + args remainder)
 *   tool_out_cap >= 64         tool result scratch
 *   event_cap  >= 16           event ring slots; must also be >=
 *                              line_cap/MA_EVENT_PAYLOAD + 8 (SSE gate)
 */
typedef struct {
    ma_msg         *msg_slots;
    uint32_t        max_msgs;
    uint8_t        *text_buf;
    uint32_t        text_cap;
    const uint8_t  *system_prompt;   /* rodata, may be NULL/0 = none     */
    uint32_t        system_len;
    const char     *model;           /* rodata NUL-terminated            */
    const ma_tool_def *tools;        /* static const array, may be NULL  */
    uint32_t        tool_count;
    uint8_t        *tool_out;
    uint32_t        tool_out_cap;
    uint8_t        *draft_buf;
    uint32_t        draft_cap;
    uint8_t        *req_buf;
    uint32_t        req_cap;
    uint8_t        *line_buf;
    uint32_t        line_cap;
    ma_event       *events;
    uint32_t        event_cap;
    /* protocol dialect (compat layer). Default openai; prov may be NULL then. */
    uint8_t         protocol;        /* ma_protocol                       */
    struct ma_pstream *prov;         /* injected provider parser or NULL  */
    int32_t         max_tokens;      /* <=0 -> default 1024               */
} ma_agent_cfg;

/* ------------------------------- middle STATE -----------------------------
 * Fully transparent for static allocation & inspection. Do not poke fields
 * from platform code; use the API. sizeof ~ 2.5KB + injected buffers.
 */
typedef struct ma_agent {
    /* subsystems */
    ma_ctx    ctx;
    ma_tools  tools;
    ma_sse    sse;
    uint8_t   protocol;              /* ma_protocol dialect               */
    struct ma_pstream *prov;         /* provider response parser or NULL  */
    ma_fifo   req;                   /* request body bytes awaiting send */
    ma_draft  draft;                 /* streaming assistant assembly     */
    /* wiring */
    ma_event *events;
    uint32_t  event_cap, ev_head, ev_count;
    uint8_t  *tool_out;
    uint32_t  tool_out_cap;
    const char *model;
    int32_t   max_tokens;            /* generation cap (anthropic/gemini) */
    /* turn state */
    uint8_t   state;                 /* ma_state                         */
    uint8_t   err;                   /* sticky ma_status, 0 = none       */
    uint8_t   finalized;             /* current response committed       */
    uint32_t  turn_seq;              /* user msg seq of in-flight turn   */
    uint32_t  asst_seq;              /* committed assistant msg seq      */
    uint8_t   exec_idx, exec_count;  /* tool execution cursor            */
    uint8_t   tool_active;           /* async tool started                */
    uint8_t   fin_buf[16];           /* finish_reason accumulation       */
    uint8_t   fin_len;
    /* resumable request builder cursor */
    struct {
        uint8_t  phase, sub;
        uint8_t  tc;
        uint32_t mi, ti, pos, slen;
    } b;
    /* stats */
    uint32_t  turns, tool_runs;
    uint64_t  bytes_in, bytes_out;
    int64_t   prompt_tokens, completion_tokens;
} ma_agent;

/* --------------------------------- API ------------------------------------ */
ma_status ma_agent_init(ma_agent *a, const ma_agent_cfg *cfg);
void      ma_agent_reset(ma_agent *a);          /* clear history + errors   */

/* INPUT. Only legal in IDLE. text: valid UTF-8, len > 0, must fit window. */
ma_status ma_agent_user(ma_agent *a, const uint8_t *text, uint32_t len);

/* OUTPUT. Pull up to cap request bytes; returns 0 when nothing pending. */
uint32_t  ma_agent_read_request(ma_agent *a, uint8_t *dst, uint32_t cap);
uint32_t  ma_agent_request_pending(const ma_agent *a);

/* INPUT. SSE bytes; only legal in AWAIT_RESP. Returns bytes consumed;
 * < len means backpressure pause (re-feed remainder) or sticky error. */
uint32_t  ma_agent_feed_response(ma_agent *a, const uint8_t *data, uint32_t len);

/* LOOP. Advance: build request / execute one tool. MA_OK or MA_AGAIN when
 * more calls needed, sticky error status otherwise. Never blocks. */
ma_status ma_agent_step(ma_agent *a);

/* OUTPUT. Pop one event; false when ring empty. */
bool      ma_agent_poll_event(ma_agent *a, ma_event *out);

ma_state  ma_agent_get_state(const ma_agent *a);
void      ma_agent_cancel_tool(ma_agent *a);

/* Normalized response injection (used by protocol adapters; the OpenAI SSE
 * path uses these internally too). Only meaningful while AWAIT_RESP. */
void ma_agent_on_content(ma_agent *a, const uint8_t *d, uint32_t len);
void ma_agent_on_reasoning(ma_agent *a, const uint8_t *d, uint32_t len);
void ma_agent_on_tool_id(ma_agent *a, uint32_t idx, const uint8_t *d, uint32_t len);
void ma_agent_on_tool_name(ma_agent *a, uint32_t idx, const uint8_t *d, uint32_t len);
void ma_agent_on_tool_args(ma_agent *a, uint32_t idx, const uint8_t *d, uint32_t len);
void ma_agent_on_finish(ma_agent *a, const uint8_t *d, uint32_t len);
void ma_agent_on_prompt_tokens(ma_agent *a, int64_t v);
void ma_agent_on_completion_tokens(ma_agent *a, int64_t v);
void ma_agent_on_done(ma_agent *a);
void ma_agent_on_error(ma_agent *a, ma_status st);
bool ma_agent_event_room(ma_agent *a, uint32_t need);
ma_status ma_agent_get_error(const ma_agent *a);

/* Internal (shared with ma_req.c): push one event, splitting long payloads. */
ma_status ma_agent_push_event(ma_agent *a, uint8_t kind, uint8_t tool_idx,
                              int32_t code, const uint8_t *data, uint32_t len);
/* Internal: resumable request builder, MA_OK=done MA_AGAIN=fifo full. */
ma_status ma_req_build(ma_agent *a);

#ifdef __cplusplus
}
#endif
#endif
