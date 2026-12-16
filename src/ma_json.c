/* ma_json.c - single-pass streaming JSON FSM. See ma_json.h for contract.
 * Only pure-memory standard headers; no malloc, no recursion, no globals. */
#include "ma_json.h"
#include <string.h>

enum {
    S_VALUE = 0, S_KEY0, S_KEY, S_COLON, S_ARRFIRST,
    S_STR, S_ESC, S_UNI, S_SUR_ESC, S_SUR_U,
    S_NUM, S_LIT, S_AFTER, S_DONE
};

static const char *const lit_text[3] = { "true", "false", "null" };
static const uint8_t lit_len[3] = { 4, 5, 4 };
static const uint8_t lit_ev[3] = { MA_JEV_TRUE, MA_JEV_FALSE, MA_JEV_NULL };

static void emit(ma_json *p, uint8_t type, uint8_t flags,
                 const uint8_t *data, uint32_t len, int64_t i64)
{
    if (p->sink) {
        ma_json_event ev;
        ev.type = type; ev.flags = flags;
        ev.data = data; ev.len = len; ev.i64 = i64;
        p->sink(p->user, &ev);
    }
}

static void fail(ma_json *p, uint8_t err, uint32_t off)
{
    if (!p->err) { p->err = err; p->err_off = off; }
}

static void after_value(ma_json *p)
{
    p->state = p->depth ? S_AFTER : S_DONE;
}

static void push(ma_json *p, uint8_t type, uint32_t off)
{
    if (p->depth >= MA_MAX_DEPTH) { fail(p, MA_JERR_DEPTH, off); return; }
    p->stack[p->depth++].type = type;
    if (type == 0) { emit(p, MA_JEV_OBJ_BEGIN, 0, 0, 0, 0); p->state = S_KEY0; }
    else           { emit(p, MA_JEV_ARR_BEGIN, 0, 0, 0, 0); p->state = S_ARRFIRST; }
}

static void pop(ma_json *p, uint8_t type, uint32_t off)
{
    if (p->depth == 0 || p->stack[p->depth - 1].type != type) {
        fail(p, MA_JERR_SYNTAX, off); return;
    }
    p->depth--;
    emit(p, type == 0 ? MA_JEV_OBJ_END : MA_JEV_ARR_END, 0, 0, 0, 0);
    after_value(p);
}

static int hexval(uint8_t c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void emit_utf8(ma_json *p, uint32_t cp)
{
    uint8_t *b = p->utf8_buf;
    uint32_t n;
    if (cp < 0x80u) { b[0] = (uint8_t)cp; n = 1; }
    else if (cp < 0x800u) {
        b[0] = (uint8_t)(0xC0u | (cp >> 6));
        b[1] = (uint8_t)(0x80u | (cp & 0x3Fu)); n = 2;
    } else if (cp < 0x10000u) {
        b[0] = (uint8_t)(0xE0u | (cp >> 12));
        b[1] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
        b[2] = (uint8_t)(0x80u | (cp & 0x3Fu)); n = 3;
    } else {
        b[0] = (uint8_t)(0xF0u | (cp >> 18));
        b[1] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu));
        b[2] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
        b[3] = (uint8_t)(0x80u | (cp & 0x3Fu)); n = 4;
    }
    emit(p, MA_JEV_STR_DATA, 0, b, n, 0);
}

/* Validate grammar of num_buf; if pure integer, parse exact int64. */
static void finish_number(ma_json *p, uint32_t off)
{
    const uint8_t *s = p->num_buf;
    uint32_t n = p->num_len, i = 0;
    bool neg = false, is_int = true, ok = true;
    uint32_t digits;

    if (n == 0) { fail(p, MA_JERR_NUMBER, off); return; }
    if (s[0] == '-') { neg = true; i = 1; }
    digits = 0;
    if (i < n && s[i] == '0') {
        i++; digits++;
        if (i < n && s[i] >= '0' && s[i] <= '9') ok = false; /* leading zero */
    } else {
        while (i < n && s[i] >= '0' && s[i] <= '9') { i++; digits++; }
    }
    if (digits == 0) ok = false;
    if (i < n && s[i] == '.') {
        is_int = false; i++; digits = 0;
        while (i < n && s[i] >= '0' && s[i] <= '9') { i++; digits++; }
        if (digits == 0) ok = false;
    }
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        is_int = false; i++;
        if (i < n && (s[i] == '+' || s[i] == '-')) i++;
        digits = 0;
        while (i < n && s[i] >= '0' && s[i] <= '9') { i++; digits++; }
        if (digits == 0) ok = false;
    }
    if (i != n) ok = false;
    if (!ok) { fail(p, MA_JERR_NUMBER, off); return; }

    int64_t v = 0;
    if (is_int) {
        uint64_t acc = 0;
        bool over = false;
        for (i = neg ? 1u : 0u; i < n; i++) {
            uint32_t d = (uint32_t)(s[i] - '0');
            if (acc > 922337203685477580ULL ||
                (acc == 922337203685477580ULL && d > (neg ? 8u : 7u))) {
                over = true; break;
            }
            acc = acc * 10u + d;
        }
        if (!over) {
            v = neg ? -(int64_t)(acc - 1u) - 1 : (int64_t)acc;
            emit(p, MA_JEV_NUMBER, MA_JF_INT, s, n, v);
            after_value(p);
            return;
        }
        /* valid JSON, just not int64-representable: deliver raw text */
    }
    emit(p, MA_JEV_NUMBER, 0, s, n, 0);
    after_value(p);
}

static void start_string(ma_json *p, bool is_key)
{
    p->str_is_key = is_key ? 1u : 0u;
    p->hi_sur = 0;
    emit(p, MA_JEV_STR_BEGIN, is_key ? MA_JF_KEY : 0, 0, 0, 0);
    p->state = S_STR;
}

static void end_string(ma_json *p, uint32_t off)
{
    if (p->hi_sur) { fail(p, MA_JERR_ESCAPE, off); return; }
    emit(p, MA_JEV_STR_END, p->str_is_key ? MA_JF_KEY : 0, 0, 0, 0);
    if (p->str_is_key) p->state = S_COLON;
    else after_value(p);
}

void ma_json_reset(ma_json *p)
{
    ma_json_sink sink = p->sink;
    void *user = p->user;
    memset(p, 0, sizeof(*p));
    p->sink = sink; p->user = user;
    p->state = S_VALUE;
}

void ma_json_init(ma_json *p, ma_json_sink sink, void *user)
{
    memset(p, 0, sizeof(*p));
    p->sink = sink; p->user = user;
    p->state = S_VALUE;
}

uint32_t ma_json_feed(ma_json *p, const uint8_t *data, uint32_t len)
{
    uint32_t pos = 0;
    const uint32_t base = p->total;

    if (p->err) return 0;

    while (pos < len && !p->err) {
        uint8_t c = data[pos];
        switch (p->state) {

        case S_STR: {
            uint32_t start = pos;
            while (pos < len) {
                c = data[pos];
                if (c == (uint8_t)'"') {
                    if (pos > start)
                        emit(p, MA_JEV_STR_DATA, 0, data + start, pos - start, 0);
                    pos++;
                    end_string(p, base + pos);
                    break;
                }
                if (c == (uint8_t)'\\') {
                    if (pos > start)
                        emit(p, MA_JEV_STR_DATA, 0, data + start, pos - start, 0);
                    pos++;
                    p->state = S_ESC;
                    break;
                }
                if (c < 0x20u) { fail(p, MA_JERR_SYNTAX, base + pos); break; }
                pos++;
            }
            if (p->err) break;
            if (p->state == S_STR) {           /* chunk ended mid-string */
                if (pos > start)
                    emit(p, MA_JEV_STR_DATA, 0, data + start, pos - start, 0);
            }
            continue;
        }

        case S_ESC: {
            uint8_t d = 0;
            switch (c) {
            case '"': case '\\': case '/': d = c; break;
            case 'b': d = 0x08; break;
            case 'f': d = 0x0C; break;
            case 'n': d = 0x0A; break;
            case 'r': d = 0x0D; break;
            case 't': d = 0x09; break;
            case 'u':
                p->uni_n = 0; p->uni_cp = 0;
                p->state = S_UNI; pos++;
                continue;
            default: fail(p, MA_JERR_ESCAPE, base + pos); break;
            }
            if (p->err) break;
            p->utf8_buf[0] = d;
            emit(p, MA_JEV_STR_DATA, 0, p->utf8_buf, 1, 0);
            p->state = S_STR; pos++;
            continue;
        }

        case S_UNI: {
            int h = hexval(c);
            if (h < 0) { fail(p, MA_JERR_ESCAPE, base + pos); break; }
            p->uni_cp = (uint16_t)((p->uni_cp << 4) | (uint16_t)h);
            pos++;
            if (++p->uni_n < 4) continue;
            {
                uint32_t cp = p->uni_cp;
                if (p->hi_sur) {
                    if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                        uint32_t full = 0x10000u +
                            ((uint32_t)(p->hi_sur - 0xD800u) << 10) +
                            (cp - 0xDC00u);
                        p->hi_sur = 0;
                        emit_utf8(p, full);
                        p->state = S_STR;
                    } else fail(p, MA_JERR_ESCAPE, base + pos);
                } else if (cp >= 0xD800u && cp <= 0xDBFFu) {
                    p->hi_sur = (uint16_t)cp;
                    p->state = S_SUR_ESC;
                } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                    fail(p, MA_JERR_ESCAPE, base + pos); /* lone low */
                } else {
                    emit_utf8(p, cp);
                    p->state = S_STR;
                }
            }
            continue;
        }

        case S_SUR_ESC:
            if (c != (uint8_t)'\\') { fail(p, MA_JERR_ESCAPE, base + pos); break; }
            p->state = S_SUR_U; pos++;
            continue;

        case S_SUR_U:
            if (c != (uint8_t)'u') { fail(p, MA_JERR_ESCAPE, base + pos); break; }
            p->uni_n = 0; p->uni_cp = 0;
            p->state = S_UNI; pos++;
            continue;

        case S_NUM:
            if ((c >= '0' && c <= '9') || c == '+' || c == '-' ||
                c == '.' || c == 'e' || c == 'E') {
                if (p->num_len >= sizeof(p->num_buf)) {
                    fail(p, MA_JERR_NUMBER, base + pos); break;
                }
                p->num_buf[p->num_len++] = c; pos++;
                continue;
            }
            finish_number(p, base + pos);   /* re-process c in new state */
            continue;

        case S_LIT:
            if (c == (uint8_t)lit_text[p->lit_id][p->lit_pos]) {
                pos++;
                if (++p->lit_pos == lit_len[p->lit_id]) {
                    emit(p, lit_ev[p->lit_id], 0, 0, 0, 0);
                    after_value(p);
                }
            } else fail(p, MA_JERR_SYNTAX, base + pos);
            continue;

        case S_VALUE:
        case S_ARRFIRST:
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') { pos++; continue; }
            if (p->state == S_ARRFIRST && c == (uint8_t)']') {
                pos++; pop(p, 1, base + pos); continue;
            }
            switch (c) {
            case '{': pos++; push(p, 0, base + pos); continue;
            case '[': pos++; push(p, 1, base + pos); continue;
            case '"': pos++; start_string(p, false); continue;
            case 't': p->lit_id = 0; p->lit_pos = 1; p->state = S_LIT; pos++; continue;
            case 'f': p->lit_id = 1; p->lit_pos = 1; p->state = S_LIT; pos++; continue;
            case 'n': p->lit_id = 2; p->lit_pos = 1; p->state = S_LIT; pos++; continue;
            default:
                if (c == '-' || (c >= '0' && c <= '9')) {
                    p->num_len = 0; p->num_buf[p->num_len++] = c;
                    p->state = S_NUM; pos++; continue;
                }
                fail(p, MA_JERR_SYNTAX, base + pos);
                break;
            }
            break;

        case S_KEY0:
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') { pos++; continue; }
            if (c == (uint8_t)'"') { pos++; start_string(p, true); continue; }
            if (c == (uint8_t)'}') { pos++; pop(p, 0, base + pos); continue; }
            fail(p, MA_JERR_SYNTAX, base + pos);
            break;

        case S_KEY:
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') { pos++; continue; }
            if (c == (uint8_t)'"') { pos++; start_string(p, true); continue; }
            fail(p, MA_JERR_SYNTAX, base + pos);
            break;

        case S_COLON:
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') { pos++; continue; }
            if (c == (uint8_t)':') { p->state = S_VALUE; pos++; continue; }
            fail(p, MA_JERR_SYNTAX, base + pos);
            break;

        case S_AFTER:
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') { pos++; continue; }
            if (c == (uint8_t)',') {
                p->state = p->stack[p->depth - 1].type == 0 ? S_KEY : S_VALUE;
                pos++; continue;
            }
            if (c == (uint8_t)'}') { pos++; pop(p, 0, base + pos); continue; }
            if (c == (uint8_t)']') { pos++; pop(p, 1, base + pos); continue; }
            fail(p, MA_JERR_SYNTAX, base + pos);
            break;

        case S_DONE:
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') { pos++; continue; }
            fail(p, MA_JERR_TRAILING, base + pos);
            break;

        default:
            fail(p, MA_JERR_SYNTAX, base + pos);
            break;
        }
    }

    p->total += pos;
    return pos;
}

ma_status ma_json_finish(ma_json *p)
{
    if (p->err) return MA_ERR_JSON;
    if (p->state == S_NUM) finish_number(p, p->total);
    if (p->err) return MA_ERR_JSON;
    if (p->state != S_DONE) { fail(p, MA_JERR_TRUNCATED, p->total); return MA_ERR_JSON; }
    return MA_OK;
}
