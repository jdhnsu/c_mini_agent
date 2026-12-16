/* ma_util.c - status strings + strict UTF-8 validation. */
#include "ma_common.h"

const char *ma_status_str(ma_status s)
{
    switch (s) {
    case MA_OK:           return "ok";
    case MA_AGAIN:        return "again";
    case MA_ERR_INVAL:    return "invalid-argument";
    case MA_ERR_NOMEM:    return "no-memory";
    case MA_ERR_FULL:     return "context-full";
    case MA_ERR_STATE:    return "bad-state";
    case MA_ERR_JSON:     return "bad-json";
    case MA_ERR_UTF8:     return "bad-utf8";
    case MA_ERR_OVERFLOW: return "buffer-overflow";
    case MA_ERR_TOOL:     return "tool-failed";
    case MA_ERR_BUSY:     return "busy";
    case MA_ERR_PROTO:    return "protocol-error";
    case MA_ERR_NET:      return "network-error";
    case MA_ERR_HTTP:     return "http-error";
    default:              return "unknown";
    }
}

bool ma_utf8_valid(const uint8_t *p, uint32_t len)
{
    uint32_t i = 0;
    while (i < len) {
        uint8_t c = p[i];
        uint32_t need, cp, k;
        if (c < 0x80u) { i++; continue; }
        if      (c >= 0xC2u && c <= 0xDFu) { need = 1; cp = c & 0x1Fu; }
        else if (c >= 0xE0u && c <= 0xEFu) { need = 2; cp = c & 0x0Fu; }
        else if (c >= 0xF0u && c <= 0xF4u) { need = 3; cp = c & 0x07u; }
        else return false;
        if (len - i <= need) return false;
        for (k = 1; k <= need; k++) {
            uint8_t b = p[i + k];
            if ((b & 0xC0u) != 0x80u) return false;
            cp = (cp << 6) | (b & 0x3Fu);
        }
        if (need == 1 && cp < 0x80u) return false;
        if (need == 2 && (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)))
            return false;
        if (need == 3 && (cp < 0x10000u || cp > 0x10FFFFu)) return false;
        i += need + 1;
    }
    return true;
}
