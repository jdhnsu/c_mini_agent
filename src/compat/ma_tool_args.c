/* Allocation-free top-level JSON object argument accessors. */
#include "ma_tool_args.h"
#include "ma_json.h"
#include <string.h>

typedef struct {
    const char *target;
    char *out;
    uint32_t cap;
    char key[32];
    uint32_t key_len;
    uint32_t value_len;
    uint32_t depth;
    uint32_t number;
    uint8_t root_object;
    uint8_t key_active;
    uint8_t value_active;
    uint8_t matched;
    uint8_t found;
    uint8_t number_mode;
    uint8_t wrong_type;
    uint8_t overflow;
} arg_ctx;

static void arg_sink(void *user, const ma_json_event *ev)
{
    arg_ctx *c = (arg_ctx *)user;
    if (ev->type == MA_JEV_OBJ_BEGIN || ev->type == MA_JEV_ARR_BEGIN) {
        if (c->depth == 1 && c->matched) c->wrong_type = 1;
        c->depth++;
        if (c->depth == 1 && ev->type == MA_JEV_OBJ_BEGIN) c->root_object = 1;
        return;
    }
    if (ev->type == MA_JEV_OBJ_END || ev->type == MA_JEV_ARR_END) {
        if (c->depth) c->depth--;
        return;
    }
    if (ev->type == MA_JEV_STR_BEGIN) {
        if ((ev->flags & MA_JF_KEY) && c->depth == 1) {
            c->key_len = 0;
            c->key_active = 1;
            c->matched = 0;
        } else if (c->depth == 1 && c->matched) {
            if (c->number_mode) c->wrong_type = 1;
            else {
                c->value_active = 1;
                c->value_len = 0;
            }
        }
        return;
    }
    if (ev->type == MA_JEV_STR_DATA) {
        if (c->key_active) {
            uint32_t n = ev->len;
            if (n > sizeof(c->key) - 1 - c->key_len)
                n = (uint32_t)sizeof(c->key) - 1 - c->key_len;
            memcpy(c->key + c->key_len, ev->data, n);
            c->key_len += n;
            c->key[c->key_len] = '\0';
        } else if (c->value_active && !c->number_mode) {
            uint32_t n = ev->len;
            if (n > c->cap - 1 - c->value_len) {
                n = c->cap > c->value_len + 1 ? c->cap - 1 - c->value_len : 0;
                c->overflow = 1;
            }
            if (n) memcpy(c->out + c->value_len, ev->data, n);
            c->value_len += n;
            c->out[c->value_len] = '\0';
        }
        return;
    }
    if (ev->type == MA_JEV_STR_END) {
        if (c->key_active) {
            c->matched = strlen(c->target) == c->key_len &&
                         memcmp(c->target, c->key, c->key_len) == 0;
            c->key_active = 0;
        } else if (c->value_active) {
            if (!c->number_mode) c->found = 1;
            c->value_active = 0;
        }
        return;
    }
    if (c->depth == 1 && c->matched && !c->key_active && !c->value_active) {
        if (ev->type == MA_JEV_NUMBER && c->number_mode &&
            (ev->flags & MA_JF_INT) && ev->i64 >= 0 && ev->i64 <= UINT32_MAX) {
            c->number = (uint32_t)ev->i64;
            c->found = 1;
        } else {
            c->wrong_type = 1;
        }
    }
}

static ma_status parse(const uint8_t *json, uint32_t len, arg_ctx *c)
{
    ma_json parser;
    ma_json_init(&parser, arg_sink, c);
    if (ma_json_feed(&parser, json, len) != len ||
        ma_json_finish(&parser) != MA_OK || !c->root_object)
        return MA_ERR_JSON;
    return MA_OK;
}

ma_status ma_tool_args_string(const uint8_t *json, uint32_t len,
                              const char *key, bool required,
                              char *out, uint32_t cap)
{
    arg_ctx c;
    ma_status st;
    if (!json || !key || !out || cap == 0) return MA_ERR_INVAL;
    memset(&c, 0, sizeof(c));
    c.target = key;
    c.out = out;
    c.cap = cap;
    out[0] = '\0';
    st = parse(json, len, &c);
    if (st != MA_OK) return st;
    if (c.wrong_type || c.overflow || (!c.found && required)) return MA_ERR_INVAL;
    return MA_OK;
}

ma_status ma_tool_args_u32(const uint8_t *json, uint32_t len,
                           const char *key, bool required,
                           uint32_t fallback, uint32_t *out)
{
    arg_ctx c;
    ma_status st;
    if (!json || !key || !out) return MA_ERR_INVAL;
    memset(&c, 0, sizeof(c));
    c.target = key;
    c.number_mode = 1;
    st = parse(json, len, &c);
    if (st != MA_OK) return st;
    if (c.wrong_type || c.overflow || (!c.found && required)) return MA_ERR_INVAL;
    *out = c.found ? c.number : fallback;
    return MA_OK;
}
