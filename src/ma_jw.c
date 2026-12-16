/* ma_jw.c - resumable JSON writer over a FIFO. Pure (string.h only). */
#include "ma_jw.h"
#include <string.h>

void ma_jw_init(ma_jw *w, ma_fifo *out) { w->out = out; }

int ma_jw_lit(ma_jw *w, const char *s)
{
    uint32_t n = (uint32_t)strlen(s);
    if (ma_fifo_free(w->out) < n) return 0;
    ma_fifo_write(w->out, (const uint8_t *)s, n);
    return 1;
}

int ma_jw_raw(ma_jw *w, const uint8_t *s, uint32_t len, uint32_t *pos)
{
    uint32_t n = len - *pos;
    uint32_t f = ma_fifo_free(w->out);
    if (n == 0) return 1;
    if (f < n) n = f;
    if (n == 0) return 0;
    ma_fifo_write(w->out, s + *pos, n);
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

int ma_jw_quoted(ma_jw *w, const uint8_t *s, uint32_t len, uint32_t *pos)
{
    uint8_t tmp[6];
    if (*pos == 0) {
        if (ma_fifo_free(w->out) < 1) return 0;
        ma_fifo_write(w->out, (const uint8_t *)"\"", 1);
        *pos = 1;
    }
    while (*pos <= len) {
        uint8_t c = s[*pos - 1];
        uint32_t f = ma_fifo_free(w->out);
        if (safe_byte(c)) {
            uint32_t run = 1, n;
            while (*pos + run <= len && safe_byte(s[*pos + run - 1])) run++;
            n = run < f ? run : f;
            if (n == 0) return 0;
            ma_fifo_write(w->out, s + *pos - 1, n);
            *pos += n;
        } else {
            uint32_t elen = encode_esc(c, tmp);
            if (f < elen) return 0;
            ma_fifo_write(w->out, tmp, elen);
            (*pos)++;
        }
    }
    if (ma_fifo_free(w->out) < 1) return 0;
    ma_fifo_write(w->out, (const uint8_t *)"\"", 1);
    (*pos)++;
    return 1;
}

int ma_jw_int(ma_jw *w, int64_t v)
{
    uint8_t buf[24];
    uint32_t n = 0, i;
    uint64_t u;
    if (ma_fifo_free(w->out) < 21) return 0;
    if (v < 0) { buf[n++] = '-'; u = (uint64_t)(-(v + 1)) + 1u; }
    else u = (uint64_t)v;
    {
        uint8_t rev[24];
        uint32_t r = 0;
        do { rev[r++] = (uint8_t)('0' + (u % 10u)); u /= 10u; } while (u);
        for (i = 0; i < r; i++) buf[n++] = rev[r - 1 - i];
    }
    ma_fifo_write(w->out, buf, n);
    return 1;
}
