/*
 * ma_req.c - resumable streaming request builder (the "JSON writer" layer).
 *
 * Emits the chat-completion request body directly into the request FIFO,
 * walking the context window message by message. NO full request string is
 * ever materialized: when the FIFO fills, the builder returns MA_AGAIN and
 * resumes from its (phase, sub, pos) cursor on the next ma_agent_step().
 *
 * Cursor semantics:
 *   pos for quoted strings: 0 = opening quote, 1..len = source bytes,
 *   len+1 = closing quote. Escapes are emitted as atomic units (<= 6 bytes),
 *   so a pause never splits an escape sequence.
 */
#include "mini_agent.h"
#include "ma_jw.h"
#include <string.h>
#ifdef MA_ENABLE_PROVIDERS
#include "ma_prov.h"
#endif

enum {
    B_MODEL_KEY = 0, B_MODEL_VAL, B_STREAM, B_MAX_TOKENS,
    B_SYS, B_MSGS, B_TOOLS, B_END, B_DONE
};

static int put_lit(ma_agent *a, const char *s)
{
    uint32_t n = (uint32_t)strlen(s);
    if (ma_fifo_free(&a->req) < n) return 0;
    ma_fifo_write(&a->req, (const uint8_t *)s, n);
    return 1;
}

static int put_raw(ma_agent *a, const uint8_t *s, uint32_t len, uint32_t *pos)
{
    uint32_t n = len - *pos;
    uint32_t f = ma_fifo_free(&a->req);
    if (n == 0) return 1;
    if (f < n) n = f;
    if (n == 0) return 0;
    ma_fifo_write(&a->req, s + *pos, n);
    *pos += n;
    return *pos == len;
}

static bool safe_byte(uint8_t c)
{
    return c >= 0x20u && c != (uint8_t)'"' && c != (uint8_t)'\\';
}

static uint32_t encode_esc(uint8_t c, uint8_t *out)
{
    static const uint8_t hexd[16] = "0123456789abcdef";
    out[0] = (uint8_t)'\\';
    switch (c) {
    case '"':  out[1] = '"';  return 2;
    case '\\': out[1] = '\\'; return 2;
    case 0x08: out[1] = 'b';  return 2;
    case 0x0C: out[1] = 'f';  return 2;
    case 0x0A: out[1] = 'n';  return 2;
    case 0x0D: out[1] = 'r';  return 2;
    case 0x09: out[1] = 't';  return 2;
    default:
        out[1] = 'u'; out[2] = '0'; out[3] = '0';
        out[4] = hexd[c >> 4]; out[5] = hexd[c & 0x0Fu];
        return 6;
    }
}

static int put_quoted(ma_agent *a, const uint8_t *s, uint32_t len, uint32_t *pos)
{
    uint8_t tmp[6];
    if (*pos == 0) {
        if (ma_fifo_free(&a->req) < 1) return 0;
        ma_fifo_write(&a->req, (const uint8_t *)"\"", 1);
        *pos = 1;
    }
    while (*pos <= len) {
        uint8_t c = s[*pos - 1];
        uint32_t f = ma_fifo_free(&a->req);
        if (safe_byte(c)) {
            uint32_t run = 1, n;
            while (*pos + run <= len && safe_byte(s[*pos + run - 1])) run++;
            n = run < f ? run : f;
            if (n == 0) return 0;
            ma_fifo_write(&a->req, s + *pos - 1, n);
            *pos += n;
        } else {
            uint32_t elen = encode_esc(c, tmp);
            if (f < elen) return 0;
            ma_fifo_write(&a->req, tmp, elen);
            (*pos)++;
        }
    }
    if (ma_fifo_free(&a->req) < 1) return 0;
    ma_fifo_write(&a->req, (const uint8_t *)"\"", 1);
    (*pos)++;
    return 1;
}

#define LIT(s)  do { if (!put_lit(a, (s))) return MA_AGAIN; } while (0)
#define QUOTED(ptr, len) \
    do { if (!put_quoted(a, (ptr), (len), &a->b.pos)) return MA_AGAIN; \
         a->b.pos = 0; } while (0)
#define RAW(ptr, len) \
    do { if (!put_raw(a, (ptr), (len), &a->b.pos)) return MA_AGAIN; \
         a->b.pos = 0; } while (0)

ma_status ma_req_build(ma_agent *a)
{
    const uint8_t *text = a->ctx.arena.buf;

#ifdef MA_ENABLE_PROVIDERS
    if (a->protocol == MA_PROTO_ANTHROPIC) return ma_req_anthropic(a);
    if (a->protocol == MA_PROTO_GEMINI) return ma_req_gemini(a);
#endif

    for (;;) {
        switch (a->b.phase) {

        case B_MODEL_KEY:
            LIT("{\"model\":");
            a->b.phase = B_MODEL_VAL;
            break;

        case B_MODEL_VAL:
            QUOTED((const uint8_t *)a->model, (uint32_t)strlen(a->model));
            a->b.phase = B_STREAM;
            break;

        case B_STREAM:
            LIT(",\"stream\":true,\"messages\":[");
            if (a->ctx.sys_len) {
                a->b.phase = B_SYS;
                a->b.sub = 0;
            } else {
                a->b.phase = B_MSGS;
                a->b.sub = 0;
                a->b.mi = 0;
            }
            break;

        case B_SYS:
            switch (a->b.sub) {
            case 0: LIT("{\"role\":\"system\",\"content\":"); a->b.sub = 1; break;
            case 1: QUOTED(a->ctx.sys, a->ctx.sys_len); a->b.sub = 2; break;
            case 2:
                LIT("}");
                a->b.phase = B_MSGS;
                a->b.sub = 0;
                a->b.mi = 0;
                break;
            default: return MA_ERR_STATE;
            }
            break;

        case B_MSGS: {
            const ma_msg *m;
            if (a->b.mi == a->ctx.count) {
                a->b.phase = B_TOOLS;
                a->b.sub = 0;
                a->b.ti = 0;
                break;
            }
            m = ma_ctx_at_c(&a->ctx, a->b.mi);
            switch (a->b.sub) {
            case 0:
                if (a->b.mi > 0 || a->ctx.sys_len) LIT(",");
                a->b.sub = m->role == MA_ROLE_USER ? 10 :
                           m->role == MA_ROLE_TOOL ? 20 : 30;
                break;
            /* USER */
            case 10: LIT("{\"role\":\"user\",\"content\":"); a->b.sub = 11; break;
            case 11: QUOTED(text + m->content_off, m->content_len); a->b.sub = 12; break;
            case 12: LIT("}"); goto next_msg;
            /* TOOL */
            case 20: LIT("{\"role\":\"tool\",\"tool_call_id\":"); a->b.sub = 21; break;
            case 21: QUOTED(text + m->tid_off, m->tid_len); a->b.sub = 22; break;
            case 22: LIT(",\"content\":"); a->b.sub = 23; break;
            case 23: QUOTED(text + m->content_off, m->content_len); a->b.sub = 24; break;
            case 24: LIT("}"); goto next_msg;
            /* ASSISTANT */
            case 30: LIT("{\"role\":\"assistant\",\"content\":"); a->b.sub = 31; break;
            case 31:
                if (m->content_len) {
                    QUOTED(text + m->content_off, m->content_len);
                } else {
                    LIT("null");
                }
                a->b.sub = 32;
                break;
            case 32:
                if (m->tc_count) {
                    LIT(",\"tool_calls\":[");
                    a->b.tc = 0;
                    a->b.sub = 33;
                } else {
                    LIT("}");
                    goto next_msg;
                }
                break;
            case 33:
                if (a->b.tc > 0) LIT(",");
                a->b.sub = 34;
                break;
            case 34: LIT("{\"id\":"); a->b.sub = 35; break;
            case 35: QUOTED(text + m->tc[a->b.tc].id_off, m->tc[a->b.tc].id_len);
                     a->b.sub = 36; break;
            case 36: LIT(",\"type\":\"function\",\"function\":{\"name\":");
                     a->b.sub = 37; break;
            case 37: QUOTED(text + m->tc[a->b.tc].name_off, m->tc[a->b.tc].name_len);
                     a->b.sub = 38; break;
            case 38: LIT(",\"arguments\":"); a->b.sub = 39; break;
            case 39: QUOTED(text + m->tc[a->b.tc].args_off, m->tc[a->b.tc].args_len);
                     a->b.sub = 40; break;
            case 40:
                LIT("}}");
                a->b.tc++;
                a->b.sub = a->b.tc == m->tc_count ? 41 : 33;
                break;
            case 41: LIT("]}"); goto next_msg;
            default: return MA_ERR_STATE;
            }
            break;
        next_msg:
            a->b.mi++;
            a->b.sub = 0;
            a->b.pos = 0;
            break;
        }

        case B_TOOLS:
            switch (a->b.sub) {
            case 0:
                LIT("]");
                a->b.sub = 10;
                break;
            case 10:
                if (a->tools.count == 0) { a->b.phase = B_END; break; }
                LIT(",\"tools\":[");
                a->b.sub = 1;
                break;
            case 1:
                if (a->b.ti > 0) LIT(",");
                a->b.sub = 2;
                break;
            case 2: LIT("{\"type\":\"function\",\"function\":{\"name\":");
                    a->b.sub = 3; break;
            case 3: QUOTED((const uint8_t *)a->tools.defs[a->b.ti].name,
                           (uint32_t)strlen(a->tools.defs[a->b.ti].name));
                    a->b.sub = 4; break;
            case 4: LIT(",\"description\":"); a->b.sub = 5; break;
            case 5: QUOTED((const uint8_t *)a->tools.defs[a->b.ti].description,
                           (uint32_t)strlen(a->tools.defs[a->b.ti].description));
                    a->b.sub = 6; break;
            case 6:
                LIT(",\"parameters\":");
                a->b.slen = (uint32_t)strlen(a->tools.defs[a->b.ti].schema);
                a->b.sub = 7;
                break;
            case 7: RAW((const uint8_t *)a->tools.defs[a->b.ti].schema, a->b.slen);
                    a->b.sub = 8; break;
            case 8:
                LIT("}}");
                a->b.ti++;
                a->b.sub = a->b.ti == a->tools.count ? 9 : 1;
                break;
            case 9: LIT("]"); a->b.phase = B_END; break;
            default: return MA_ERR_STATE;
            }
            break;

        case B_END:
            LIT(",\"max_tokens\":");
            a->b.phase = B_MAX_TOKENS;
            break;

        case B_MAX_TOKENS: {
            ma_jw w;
            ma_jw_init(&w, &a->req);
            if (!ma_jw_int(&w, a->max_tokens)) return MA_AGAIN;
            LIT("}");
            a->b.phase = B_DONE;
            return MA_OK;
        }

        default: /* B_DONE */
            return MA_OK;
        }
    }
}
