/* ma_fast.c - schema-directed chunk extractor (hot path).
 * Single pass, SWAR string scanning, zero-copy spans, no allocation.
 * Any anomaly => return -1 => caller falls back to ma_json + ma_route. */
#include "ma_fast.h"
#include <string.h>

/* Decode/batch scratch embedded in the on-stack scanner state. Kept small so
 * the whole call chain fits a 2KB MCU stack; tune down for tiny targets. */
#ifndef MA_FAST_DEC_SIZE
#define MA_FAST_DEC_SIZE 256
#endif

enum { M_ROOT = 0, M_CHOICE, M_DELTA, M_TC, M_FUNC, M_USAGE };

typedef struct {
    const uint8_t *p, *end;
    const ma_sse_cb *cb;
    void *user;
    int32_t *cur_tc;
    uint8_t key[32];
    uint8_t dec[MA_FAST_DEC_SIZE];
    uint32_t dec_len;
    int emitted;
} fast;

#if defined(__GNUC__)
#define MA_INLINE static inline __attribute__((always_inline))
#else
#define MA_INLINE static inline
#endif

/* ------------------------------ SWAR helpers ---------------------------- */

typedef uintptr_t uword;
#define WBYTES   ((uint32_t)sizeof(uword))
#define ONES     ((uword)-1 / 255u)
#define HIGHS    (ONES * 128u)
#define HASZERO(v) (((v) - ONES) & ~(v) & HIGHS)
#define HASLESS(v, n) (((v) - ONES * (n)) & ~(v) & HIGHS)

static int hexval(uint8_t c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

MA_INLINE void ws(fast *f)
{
    while (f->p < f->end) {
        uint8_t c = *f->p;
        if (c > 0x20u) return;                 /* common case: compact JSON */
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') f->p++;
        else break;
    }
}

MA_INLINE int peek(fast *f)
{
    return f->p < f->end ? (int)*f->p : -1;
}

/* Lenient string skip for UNKNOWN fields: SIMD memchr for the closing quote,
 * backslash-parity check for escaped quotes. Structural bytes only; escape
 * grammar inside irrelevant fields is not validated (extracted fields ARE
 * fully validated by scan_str). */
MA_INLINE int skip_str_lenient(fast *f)
{
    const uint8_t *p = f->p;      /* at opening quote */
    for (;;) {
        const uint8_t *q = (const uint8_t *)memchr(p + 1, '"', (size_t)(f->end - p - 1));
        const uint8_t *t;
        uint32_t bs = 0;
        if (!q) return -1;
        t = q;
        while (t > p + 1 && t[-1] == (uint8_t)'\\') { bs++; t--; }
        if (bs & 1u) { p = q; continue; }      /* escaped quote: keep going */
        f->p = q + 1;
        return 0;
    }
}

/* Scan a string (p at opening quote). Zero-copy span out; esc flag.
 * Validates escapes & surrogate pairing even when skipping. */
static int scan_str(fast *f, const uint8_t **s, uint32_t *n, int *esc)
{
    const uint8_t *p = f->p + 1;
    const uint8_t *start = p, *end = f->end;
    int e = 0;

    for (;;) {
        if ((uint32_t)(end - p) >= WBYTES) {
            uword v;
            memcpy(&v, p, WBYTES);
            uword m = HASZERO(v ^ (ONES * 0x22u)) |
                      HASZERO(v ^ (ONES * 0x5Cu)) | HASLESS(v, 0x20u);
            if (!m) { p += WBYTES; continue; }
        }
        if (p >= end) return -1;
        uint8_t c = *p;
        if (c == (uint8_t)'"') {
            *s = start; *n = (uint32_t)(p - start); *esc = e;
            f->p = p + 1;
            return 0;
        }
        if (c < 0x20u) return -1;
        if (c != (uint8_t)'\\') { p++; continue; }
        e = 1;
        p++;
        if (p >= end) return -1;
        c = *p;
        switch (c) {
        case '"': case '\\': case '/': case 'b': case 'f':
        case 'n': case 'r': case 't':
            p++; break;
        case 'u': {
            uint32_t cp = 0;
            int k;
            if ((uint32_t)(end - p) < 5) return -1;
            for (k = 1; k <= 4; k++) {
                int h = hexval(p[k]);
                if (h < 0) return -1;
                cp = (cp << 4) | (uint32_t)h;
            }
            p += 5;
            if (cp >= 0xD800u && cp <= 0xDBFFu) {
                uint32_t lo = 0;
                if ((uint32_t)(end - p) < 6 || p[0] != '\\' || p[1] != 'u')
                    return -1;
                for (k = 2; k <= 5; k++) {
                    int h = hexval(p[k]);
                    if (h < 0) return -1;
                    lo = (lo << 4) | (uint32_t)h;
                }
                if (lo < 0xDC00u || lo > 0xDFFFu) return -1;
                p += 6;
            } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                return -1;
            }
            break;
        }
        default: return -1;
        }
    }
}

/* ------------------------------ decoding -------------------------------- */

typedef void (*emit_fn)(fast *, const uint8_t *, uint32_t);

static void emit_content(fast *f, const uint8_t *d, uint32_t n) { f->emitted = 1; f->cb->on_content(f->user, d, n); }
static void emit_reasoning(fast *f, const uint8_t *d, uint32_t n)
{
    f->emitted = 1;
    if (f->cb->on_reasoning) f->cb->on_reasoning(f->user, d, n);
}
static void emit_finish(fast *f, const uint8_t *d, uint32_t n)  { f->emitted = 1; f->cb->on_finish(f->user, d, n); }
static void emit_id(fast *f, const uint8_t *d, uint32_t n)      { f->emitted = 1; f->cb->on_tool_id(f->user, (uint32_t)*f->cur_tc, d, n); }
static void emit_name(fast *f, const uint8_t *d, uint32_t n)    { f->emitted = 1; f->cb->on_tool_name(f->user, (uint32_t)*f->cur_tc, d, n); }
static void emit_args(fast *f, const uint8_t *d, uint32_t n)    { f->emitted = 1; f->cb->on_tool_args(f->user, (uint32_t)*f->cur_tc, d, n); }

static void dec_append(fast *f, const uint8_t *d, uint32_t n, emit_fn emit)
{
    if (f->dec_len + n > sizeof(f->dec)) {
        if (f->dec_len) { emit(f, f->dec, f->dec_len); f->dec_len = 0; }
        while (n > sizeof(f->dec)) {
            emit(f, d, sizeof(f->dec));
            d += sizeof(f->dec); n -= sizeof(f->dec);
        }
    }
    memcpy(f->dec + f->dec_len, d, n);
    f->dec_len += n;
}

static uint32_t hex4(const uint8_t *p)
{
    return ((uint32_t)hexval(p[0]) << 12) | ((uint32_t)hexval(p[1]) << 8) |
           ((uint32_t)hexval(p[2]) << 4) | (uint32_t)hexval(p[3]);
}

/* Extract string value: SINGLE-PASS scan + decode.
 * Escape-free runs are emitted zero-copy; once an escape is seen, output is
 * batched through f->dec (order preserved: earlier runs already emitted). */
static int extract_str(fast *f, emit_fn emit)
{
    const uint8_t *p = f->p + 1;      /* past opening quote */
    const uint8_t *end = f->end;
    int buffered = 0;

    f->dec_len = 0;
    for (;;) {
        const uint8_t *q, *b, *stop;
        /* memchr is SIMD on glibc and standard/portable everywhere. Bounded
         * searches keep the escape-free case to two short scans. */
        q = (const uint8_t *)memchr(p, '"', (size_t)(end - p));
        if (!q) return -1;
        b = (const uint8_t *)memchr(p, '\\', (size_t)(q - p));
        stop = b ? b : q;
        /* deliver the safe run [p, stop) */
        if (stop > p) {
            if (buffered) dec_append(f, p, (uint32_t)(stop - p), emit);
            else emit(f, p, (uint32_t)(stop - p));
        }
        if (!b) {
            f->p = q + 1;
            if (f->dec_len) emit(f, f->dec, f->dec_len);
            return 0;
        }
        /* escape */
        {
            const uint8_t *e = b + 1;
            uint8_t out[4];
            uint32_t ol = 0;
            if (e >= end) return -1;
            switch (*e) {
            case '"': case '\\': case '/': out[ol++] = *e; e++; break;
            case 'b': out[ol++] = 0x08; e++; break;
            case 'f': out[ol++] = 0x0C; e++; break;
            case 'n': out[ol++] = 0x0A; e++; break;
            case 'r': out[ol++] = 0x0D; e++; break;
            case 't': out[ol++] = 0x09; e++; break;
            case 'u': {
                uint32_t cp = 0;
                int k;
                if ((uint32_t)(end - e) < 5) return -1;
                for (k = 1; k <= 4; k++) {
                    int h = hexval(e[k]);
                    if (h < 0) return -1;
                    cp = (cp << 4) | (uint32_t)h;
                }
                e += 5;
                if (cp >= 0xD800u && cp <= 0xDBFFu) {
                    uint32_t lo = 0;
                    if ((uint32_t)(end - e) < 6 || e[0] != '\\' || e[1] != 'u')
                        return -1;
                    for (k = 2; k <= 5; k++) {
                        int h = hexval(e[k]);
                        if (h < 0) return -1;
                        lo = (lo << 4) | (uint32_t)h;
                    }
                    if (lo < 0xDC00u || lo > 0xDFFFu) return -1;
                    e += 6;
                    cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                    return -1;
                }
                if (cp < 0x80u) { out[ol++] = (uint8_t)cp; }
                else if (cp < 0x800u) {
                    out[ol++] = (uint8_t)(0xC0u | (cp >> 6));
                    out[ol++] = (uint8_t)(0x80u | (cp & 0x3Fu));
                } else if (cp < 0x10000u) {
                    out[ol++] = (uint8_t)(0xE0u | (cp >> 12));
                    out[ol++] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
                    out[ol++] = (uint8_t)(0x80u | (cp & 0x3Fu));
                } else {
                    out[ol++] = (uint8_t)(0xF0u | (cp >> 18));
                    out[ol++] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu));
                    out[ol++] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
                    out[ol++] = (uint8_t)(0x80u | (cp & 0x3Fu));
                }
                break;
            }
            default: return -1;
            }
            buffered = 1;
            dec_append(f, out, ol, emit);
            p = e;
        }
    }
}

/* Read object key into f->key; returns length, 255 = unmatchable. */
static uint32_t read_key(fast *f)
{
    const uint8_t *s;
    uint32_t n;
    int esc;
    if (scan_str(f, &s, &n, &esc)) return 255;
    if (!esc) {
        if (n >= sizeof(f->key)) return 255;
        memcpy(f->key, s, n);
        return n;
    }
    {
        uint32_t i = 0, o = 0;
        while (i < n && o < sizeof(f->key)) {
            uint8_t c = s[i];
            if (c != (uint8_t)'\\') { f->key[o++] = c; i++; continue; }
            i++;
            c = s[i++];
            switch (c) {
            case 'b': f->key[o++] = 0x08; break;
            case 'f': f->key[o++] = 0x0C; break;
            case 'n': f->key[o++] = 0x0A; break;
            case 'r': f->key[o++] = 0x0D; break;
            case 't': f->key[o++] = 0x09; break;
            case 'u': {
                uint32_t cp = hex4(s + i);
                i += 4;
                if (cp >= 0xD800u && cp <= 0xDBFFu) {
                    uint32_t lo = hex4(s + i + 2);
                    i += 6;
                    cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                }
                if (cp < 0x80u) f->key[o++] = (uint8_t)cp;
                else return 255;   /* non-ASCII key: never matches schema */
                break;
            }
            default: f->key[o++] = c; break;
            }
        }
        return i == n ? o : 255;
    }
}

/* ------------------------------ skipping -------------------------------- */

MA_INLINE int skip_num(fast *f)
{
    const uint8_t *s = f->p;
    uint32_t n = 0, i = 0, digits;
    int ok = 1;
    while (f->p < f->end) {
        uint8_t c = *f->p;
        if ((c >= '0' && c <= '9') || c == '+' || c == '-' ||
            c == '.' || c == 'e' || c == 'E') { f->p++; n++; }
        else break;
    }
    if (n == 0 || n > 40) return -1;
    if (s[0] == '-') i = 1;
    digits = 0;
    if (i < n && s[i] == '0') {
        i++; digits++;
        if (i < n && s[i] >= '0' && s[i] <= '9') ok = 0;
    } else {
        while (i < n && s[i] >= '0' && s[i] <= '9') { i++; digits++; }
    }
    if (!digits) ok = 0;
    if (i < n && s[i] == '.') {
        i++; digits = 0;
        while (i < n && s[i] >= '0' && s[i] <= '9') { i++; digits++; }
        if (!digits) ok = 0;
    }
    if (i < n && (s[i] == 'e' || s[i] == 'E')) {
        i++;
        if (i < n && (s[i] == '+' || s[i] == '-')) i++;
        digits = 0;
        while (i < n && s[i] >= '0' && s[i] <= '9') { i++; digits++; }
        if (!digits) ok = 0;
    }
    if (i != n || !ok) return -1;
    return 0;
}

MA_INLINE int skip_literal(fast *f, const char *lit, uint32_t n)
{
    if ((uint32_t)(f->end - f->p) < n || memcmp(f->p, lit, n) != 0) return -1;
    f->p += n;
    return 0;
}

/* Inline scalar skip. Returns 0 ok, -1 error, 1 = not a scalar (container). */
MA_INLINE int skip_scalar(fast *f, int c)
{
    if (c == '"') return skip_str_lenient(f);
    if (c == '-' || (c >= '0' && c <= '9')) return skip_num(f);
    if (c == 't') return skip_literal(f, "true", 4);
    if (c == 'f') return skip_literal(f, "false", 5);
    if (c == 'n') return skip_literal(f, "null", 4);
    return 1;
}

#define SKIP_ANY(c) do { \
    int r_ = skip_scalar(f, (c)); \
    if (r_ < 0) return -1; \
    if (r_ > 0 && skip_value(f)) return -1; \
} while (0)

/* Iterative any-value skipper (explicit stack, no recursion).
 * Scalars are handled inline without setting up the FSM. */
static int skip_value(fast *f)
{
    uint8_t stack[MA_MAX_DEPTH];
    uint32_t depth = 0;
    int st = 0;   /* 0=value 1=after 2=obj-key-or-end 3=arr-val-or-end */

    ws(f);
    {
        int c = peek(f);
        if (c == '"') return skip_str_lenient(f);
        if (c == '-' || (c >= '0' && c <= '9')) return skip_num(f);
        if (c == 't') return skip_literal(f, "true", 4);
        if (c == 'f') return skip_literal(f, "false", 5);
        if (c == 'n') return skip_literal(f, "null", 4);
    }

    for (;;) {
        ws(f);
        int c = peek(f);
        if (c < 0) return -1;
        switch (st) {
        case 0:
            if (c == '"') {
                if (skip_str_lenient(f)) return -1;
                st = 1;
            } else if (c == '{') {
                if (depth >= MA_MAX_DEPTH) return -1;
                stack[depth++] = 0; f->p++; st = 2;
            } else if (c == '[') {
                if (depth >= MA_MAX_DEPTH) return -1;
                stack[depth++] = 1; f->p++; st = 3;
            } else if (c == '-' || (c >= '0' && c <= '9')) {
                if (skip_num(f)) return -1;
                st = 1;
            } else if (c == 't') { if (skip_literal(f, "true", 4)) return -1; st = 1; }
            else if (c == 'f')   { if (skip_literal(f, "false", 5)) return -1; st = 1; }
            else if (c == 'n')   { if (skip_literal(f, "null", 4)) return -1; st = 1; }
            else return -1;
            break;
        case 1:
            if (depth == 0) return 0;
            if (c == ',') { f->p++; st = stack[depth - 1] == 0 ? 2 : 0; }
            else if (c == '}' && stack[depth - 1] == 0) { f->p++; depth--; st = 1; }
            else if (c == ']' && stack[depth - 1] == 1) { f->p++; depth--; st = 1; }
            else return -1;
            break;
        case 2:
            if (c == '}') { f->p++; depth--; st = 1; break; }
            if (c != '"') return -1;
            if (skip_str_lenient(f)) return -1;
            ws(f);
            if (peek(f) != ':') return -1;
            f->p++;
            st = 0;
            break;
        case 3:
            if (c == ']') { f->p++; depth--; st = 1; }
            else st = 0;
            break;
        default: return -1;
        }
    }
}

/* strict integer reader (index / usage tokens).
 * returns 0 = integer parsed, 1 = valid non-integer number skipped, -1 = bad */
static int read_int_or_skip(fast *f, int64_t *out)
{
    const uint8_t *s;
    uint32_t n = 0, i;
    uint64_t acc = 0;
    int neg = 0, is_int = 1;
    ws(f);
    s = f->p;
    while (f->p < f->end) {
        uint8_t c = *f->p;
        if ((c >= '0' && c <= '9') || c == '+' || c == '-' ||
            c == '.' || c == 'e' || c == 'E') { f->p++; n++; }
        else break;
    }
    if (n == 0) return -1;
    for (i = 0; i < n; i++)
        if (s[i] == '.' || s[i] == 'e' || s[i] == 'E') { is_int = 0; break; }
    if (!is_int) {
        f->p = s;
        return skip_num(f) == 0 ? 1 : -1;
    }
    i = 0;
    if (s[0] == '-') { neg = 1; i = 1; }
    if (i == n) return -1;
    if (s[i] == '0' && n - i > 1) return -1;   /* leading zero: let generic reject */
    for (; i < n; i++) {
        uint32_t d;
        if (s[i] < '0' || s[i] > '9') return -1;
        d = (uint32_t)(s[i] - '0');
        if (acc > 922337203685477580ULL ||
            (acc == 922337203685477580ULL && d > (neg ? 8u : 7u))) {
            /* valid JSON, not int64: skip it (generic path ignores it too) */
            f->p = s;
            return skip_num(f) == 0 ? 1 : -1;
        }
        acc = acc * 10u + d;
    }
    *out = neg ? -(int64_t)(acc - 1u) - 1 : (int64_t)acc;
    return 0;
}

/* ------------------------------ schema walk ----------------------------- */

static int walk_obj(fast *f, int mode);

static int walk_arr(fast *f, int elem_mode)
{
    ws(f);
    if (peek(f) != '[') return -1;
    f->p++;
    ws(f);
    if (peek(f) == ']') { f->p++; return 0; }
    for (;;) {
        if (walk_obj(f, elem_mode)) return -1;
        ws(f);
        int c = peek(f);
        if (c == ',') {
            f->p++;
            ws(f);
            if (peek(f) == ']') return -1;   /* trailing comma */
            continue;
        }
        if (c == ']') { f->p++; return 0; }
        return -1;
    }
}

#define KM(s) (kl == (uint32_t)(sizeof(s) - 1) && memcmp(k, (s), sizeof(s) - 1) == 0)

/* Object walker with inlined schema dispatch (single hot function). */
static int walk_obj(fast *f, int mode)
{
    int first = 1;
    ws(f);
    if (peek(f) != '{') return -1;
    f->p++;
    for (;;) {
        int c, vc;
        uint32_t kl;
        const uint8_t *k;
        ws(f);
        c = peek(f);
        if (c == '}') {
            if (!first) return -1;         /* trailing comma */
            f->p++;
            return 0;
        }
        first = 0;
        if (c != '"') return -1;
        /* raw key scan: tight byte loop (keys are short), no copy, no hash;
         * escaped keys take the decoding slow path. */
        k = f->p + 1;
        {
            const uint8_t *q = k;
            while (q < f->end && *q != (uint8_t)'"' && *q != (uint8_t)'\\') q++;
            if (q < f->end && *q == (uint8_t)'"') {
                kl = (uint32_t)(q - k);
                f->p = q + 1;
            } else if (q < f->end) {
                kl = read_key(f);          /* escaped key: decodes into f->key */
                k = f->key;
            } else {
                return -1;
            }
        }
        ws(f);
        if (peek(f) != ':') return -1;
        f->p++;
        ws(f);
        vc = peek(f);
        if (vc < 0) return -1;

        switch (mode) {
        case M_ROOT:
            if (KM("choices")) { if (walk_arr(f, M_CHOICE)) return -1; break; }
            if (KM("usage"))   { if (walk_obj(f, M_USAGE)) return -1; break; }
            SKIP_ANY(vc);
            break;
        case M_CHOICE:
            if (KM("delta")) { if (walk_obj(f, M_DELTA)) return -1; break; }
            if (KM("finish_reason")) {
                if (vc == '"') { if (extract_str(f, emit_finish)) return -1; }
                else SKIP_ANY(vc);
                break;
            }
            SKIP_ANY(vc);
            break;
        case M_DELTA:
            if (KM("reasoning_content")) {
                if (vc == '"') { if (extract_str(f, emit_reasoning)) return -1; }
                else SKIP_ANY(vc);
                break;
            }
            if (KM("content")) {
                if (vc == '"') { if (extract_str(f, emit_content)) return -1; }
                else SKIP_ANY(vc);
                break;
            }
            if (KM("tool_calls")) { if (walk_arr(f, M_TC)) return -1; break; }
            SKIP_ANY(vc);
            break;
        case M_TC:
            if (KM("index")) {
                int64_t v;
                int r = read_int_or_skip(f, &v);
                if (r != 0) return -1;
                if (v < 0 || v >= MA_MAX_TOOL_CALLS) return -1;
                *f->cur_tc = (int32_t)v;
                break;
            }
            if (KM("id")) {
                if (vc == '"') { if (extract_str(f, emit_id)) return -1; }
                else SKIP_ANY(vc);
                break;
            }
            if (KM("function")) { if (walk_obj(f, M_FUNC)) return -1; break; }
            SKIP_ANY(vc);
            break;
        case M_FUNC:
            if (KM("name")) {
                if (vc == '"') { if (extract_str(f, emit_name)) return -1; }
                else SKIP_ANY(vc);
                break;
            }
            if (KM("arguments")) {
                if (vc == '"') { if (extract_str(f, emit_args)) return -1; }
                else SKIP_ANY(vc);
                break;
            }
            SKIP_ANY(vc);
            break;
        case M_USAGE: {
            int64_t v;
            int r;
            if (KM("prompt_tokens")) {
                r = read_int_or_skip(f, &v);
                if (r < 0) return -1;
                if (r == 0) { f->emitted = 1; f->cb->on_prompt_tokens(f->user, v); }
                break;
            }
            if (KM("completion_tokens")) {
                r = read_int_or_skip(f, &v);
                if (r < 0) return -1;
                if (r == 0) { f->emitted = 1; f->cb->on_completion_tokens(f->user, v); }
                break;
            }
            SKIP_ANY(vc);
            break;
        }
        default:
            SKIP_ANY(vc);
            break;
        }

        ws(f);
        c = peek(f);
        if (c == ',') { f->p++; continue; }
        if (c == '}') { f->p++; return 0; }
        return -1;
    }
}

/* ------------------------- marker fast lane ----------------------------- */
/* Inside a JSON string every quote is escaped (\"), so a raw search for an
 * UNESCAPED key marker like "content":" can only match at a real key slot.
 * The dominant small content-delta chunk is extracted by: anchor-search for
 * the content key, buffer its value, then a LOCAL tail-check confirms the
 * chunk is a pure content(+finish_reason) delta. Only then do we emit, so a
 * fallback to the structural walker never duplicates events. Tool-call,
 * usage, large-content and unusual chunks use the structural walker. */

/* c-anchored search for the content key marker (few 'c' candidates). */
static const uint8_t *find_content(const uint8_t *p, const uint8_t *end)
{
    while (p < end) {
        const uint8_t *q = (const uint8_t *)memchr(p, 'c', (size_t)(end - p));
        if (!q) return NULL;
        if ((uint32_t)(end - q) >= 10 && memcmp(q, "content\":\"", 10) == 0)
            return q - 1;                  /* include the leading quote */
        p = q + 1;
    }
    return NULL;
}

static const uint8_t *skip_ws_ptr(const uint8_t *p, const uint8_t *end)
{
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
    return p;
}

/* Scan the string at f->p (opening quote) into f->dec, NO emit.
 * Returns 0 = ok (*after = end), 1 = dec overflow (use large path),
 *        -1 = malformed. */
static int scan_buffered(fast *f, const uint8_t **after)
{
    const uint8_t *p = f->p + 1, *end = f->end;
    f->dec_len = 0;
    for (;;) {
        const uint8_t *q = (const uint8_t *)memchr(p, '"', (size_t)(end - p));
        const uint8_t *b, *stop, *e;
        uint8_t out[4];
        uint32_t ol = 0;
        if (!q) return -1;
        b = (const uint8_t *)memchr(p, '\\', (size_t)(q - p));
        stop = b ? b : q;
        if (stop > p) {
            if (f->dec_len + (uint32_t)(stop - p) > sizeof(f->dec)) return 1;
            memcpy(f->dec + f->dec_len, p, (size_t)(stop - p));
            f->dec_len += (uint32_t)(stop - p);
        }
        if (!b) { *after = q + 1; return 0; }
        e = b + 1;
        if (e >= end) return -1;
        switch (*e) {
        case '"': case '\\': case '/': out[ol++] = *e; e++; break;
        case 'b': out[ol++] = 0x08; e++; break;
        case 'f': out[ol++] = 0x0C; e++; break;
        case 'n': out[ol++] = 0x0A; e++; break;
        case 'r': out[ol++] = 0x0D; e++; break;
        case 't': out[ol++] = 0x09; e++; break;
        case 'u': {
            uint32_t cp = 0;
            int k;
            if ((uint32_t)(end - e) < 5) return -1;
            for (k = 1; k <= 4; k++) {
                int h = hexval(e[k]);
                if (h < 0) return -1;
                cp = (cp << 4) | (uint32_t)h;
            }
            e += 5;
            if (cp >= 0xD800u && cp <= 0xDBFFu) {
                uint32_t lo = 0;
                if ((uint32_t)(end - e) < 6 || e[0] != '\\' || e[1] != 'u') return -1;
                for (k = 2; k <= 5; k++) {
                    int h = hexval(e[k]);
                    if (h < 0) return -1;
                    lo = (lo << 4) | (uint32_t)h;
                }
                if (lo < 0xDC00u || lo > 0xDFFFu) return -1;
                e += 6;
                cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
            } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                return -1;
            }
            if (cp < 0x80u) out[ol++] = (uint8_t)cp;
            else if (cp < 0x800u) {
                out[ol++] = (uint8_t)(0xC0u | (cp >> 6));
                out[ol++] = (uint8_t)(0x80u | (cp & 0x3Fu));
            } else if (cp < 0x10000u) {
                out[ol++] = (uint8_t)(0xE0u | (cp >> 12));
                out[ol++] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
                out[ol++] = (uint8_t)(0x80u | (cp & 0x3Fu));
            } else {
                out[ol++] = (uint8_t)(0xF0u | (cp >> 18));
                out[ol++] = (uint8_t)(0x80u | ((cp >> 12) & 0x3Fu));
                out[ol++] = (uint8_t)(0x80u | ((cp >> 6) & 0x3Fu));
                out[ol++] = (uint8_t)(0x80u | (cp & 0x3Fu));
            }
            break;
        }
        default: return -1;
        }
        if (f->dec_len + ol > sizeof(f->dec)) return 1;
        memcpy(f->dec + f->dec_len, out, ol);
        f->dec_len += ol;
        p = e;
    }
}

/* Tail-check from content end: } (delta) [, "finish_reason":<val>]
 * } (choice) ] (choices) } (root) end. 0 = ok, -1 = deviation.
 * *fin_val = finish_reason's opening quote when it is a string. */
static int tail_check(fast *f, const uint8_t *after, const uint8_t **fin_val)
{
    const uint8_t *p, *end = f->end;
    *fin_val = NULL;
    p = skip_ws_ptr(after, end);
    if (p >= end || *p != (uint8_t)'}') return -1;
    p = skip_ws_ptr(p + 1, end);
    if (p < end && *p == (uint8_t)',') {
        p = skip_ws_ptr(p + 1, end);
        if ((uint32_t)(end - p) < 16 || memcmp(p, "\"finish_reason\":", 16) != 0)
            return -1;
        p = skip_ws_ptr(p + 16, end);
        if (p >= end) return -1;
        if (*p == (uint8_t)'"') {
            const uint8_t *s; uint32_t n; int esc;
            *fin_val = p;
            f->p = p;
            if (scan_str(f, &s, &n, &esc)) return -1;
            p = f->p;
        } else if ((uint32_t)(end - p) >= 4 && memcmp(p, "null", 4) == 0) {
            p += 4;
        } else {
            return -1;
        }
        p = skip_ws_ptr(p, end);
    }
    if (p >= end || *p != (uint8_t)'}') return -1;   /* close choice */
    p = skip_ws_ptr(p + 1, end);
    if (p >= end || *p != (uint8_t)']') return -1;   /* close choices */
    p = skip_ws_ptr(p + 1, end);
    if (p >= end || *p != (uint8_t)'}') return -1;   /* close root */
    p = skip_ws_ptr(p + 1, end);
    if (p != end) return -1;                        /* trailing (usage?) */
    return 0;
}

/* Returns 0 = lane not applicable (nothing emitted, do structural walk),
 *         1 = lane succeeded,
 *        -1 = lane failed AFTER emitting (report error, do NOT re-parse). */
static int try_content_fastlane(fast *f)
{
    const uint8_t *m, *q, *end = f->end;
    const uint8_t *after = NULL, *fin_val = NULL, *val_quote;
    uint32_t content_len = 0;
    int buffered = 0;

    m = find_content(f->p, end);
    if (!m) return 0;
    /* marker must sit at a key slot: previous non-ws byte is '{' or ',' */
    q = m;
    while (q > f->p && (q[-1] == ' ' || q[-1] == '\t' ||
                        q[-1] == '\n' || q[-1] == '\r')) q--;
    if (q == f->p || (q[-1] != (uint8_t)'{' && q[-1] != (uint8_t)',')) return 0;

    val_quote = m + 10;
    f->p = val_quote;
    {
        int r = scan_buffered(f, &after);
        if (r == -1) return 0;                 /* malformed -> structural */
        if (r == 0) { buffered = 1; content_len = f->dec_len; }
        else {                                 /* overflow: large path */
            const uint8_t *s; uint32_t n; int esc;
            f->p = val_quote;
            if (scan_str(f, &s, &n, &esc)) return 0;
            after = f->p;
        }
    }
    if (tail_check(f, after, &fin_val)) return 0;

    /* confirmed: emit content, then finish_reason if present */
    if (buffered) {
        if (content_len) emit_content(f, f->dec, content_len);
    } else {
        f->p = val_quote;
        if (extract_str(f, emit_content)) return -1;
    }
    if (fin_val) {
        f->p = fin_val;
        if (extract_str(f, emit_finish)) return -1;
    }
    return 1;
}

int ma_fast_chunk(const uint8_t *json, uint32_t len,
                  const ma_sse_cb *cb, void *user, int32_t *cur_tc)
{
    fast f;
    int lane;
    f.p = json;
    f.end = json + len;
    f.cb = cb;
    f.user = user;
    f.cur_tc = cur_tc;
    f.dec_len = 0;
    f.emitted = 0;
    lane = try_content_fastlane(&f);
    if (lane == 1) return 0;
    if (lane == -1) return -2;
    f.p = json;                          /* reset for structural walk */
    f.dec_len = 0;
    if (walk_obj(&f, M_ROOT)) return f.emitted ? -2 : -1;
    ws(&f);
    if (f.p != f.end) return f.emitted ? -2 : -1;
    return 0;
}
