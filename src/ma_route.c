/* ma_route.c - path matcher. No allocation, bounded work per event. */
#include "ma_route.h"
#include <string.h>

#define FNV_OFFSET 2166136261u
#define FNV_PRIME  16777619u

uint32_t ma_fnv1a(const char *s, uint32_t len)
{
    uint32_t h = FNV_OFFSET;
    uint32_t i;
    for (i = 0; i < len; i++) {
        h ^= (uint8_t)s[i];
        h *= FNV_PRIME;
    }
    return h;
}

void ma_route_init(ma_route *r, const ma_route_path *paths, uint8_t npaths)
{
    memset(r, 0, sizeof(*r));
    r->paths = paths;
    r->npaths = npaths > MA_ROUTE_MAX_PATHS ? MA_ROUTE_MAX_PATHS : npaths;
}

void ma_route_reset(ma_route *r)
{
    r->depth = 0;
    r->hashing = 0;
    r->str_active = 0;
}

static bool match(const ma_route *r, const ma_route_path *p)
{
    uint8_t i;
    if (p->nsteps != r->depth) return false;
    for (i = 0; i < r->depth; i++) {
        const ma_route_step *s = &p->steps[i];
        switch (s->kind) {
        case MA_RS_KEY:
            if (r->frames[i].type != 0 || !r->frames[i].key_valid ||
                r->frames[i].key_hash != s->hash ||
                r->frames[i].key_len != s->klen)
                return false;
            break;
        case MA_RS_INDEX:
            if (r->frames[i].type != 1 || r->frames[i].index != (uint32_t)s->index)
                return false;
            break;
        default: /* MA_RS_ANY_INDEX */
            if (r->frames[i].type != 1) return false;
            break;
        }
    }
    return true;
}

static void note_index(ma_route *r)
{
    if (r->depth > 0) {
        uint8_t t = r->depth - 1;
        if (r->frames[t].type == 1)
            r->frames[t].index = r->frames[t].count++;
    }
}

static void push_frame(ma_route *r, uint8_t type)
{
    if (r->depth >= MA_MAX_DEPTH) return; /* parser already failed on depth */
    r->frames[r->depth].type = type;
    r->frames[r->depth].key_valid = 0;
    r->frames[r->depth].count = 0;
    r->frames[r->depth].index = 0;
    r->depth++;
}

void ma_route_sink_fn(void *user, const ma_json_event *ev)
{
    ma_route *r = (ma_route *)user;
    uint8_t i;

    switch (ev->type) {
    case MA_JEV_OBJ_BEGIN:
    case MA_JEV_ARR_BEGIN:
        note_index(r);
        push_frame(r, ev->type == MA_JEV_OBJ_BEGIN ? 0 : 1);
        return;

    case MA_JEV_OBJ_END:
    case MA_JEV_ARR_END:
        if (r->depth) r->depth--;
        return;

    case MA_JEV_STR_BEGIN:
        if (ev->flags & MA_JF_KEY) {
            r->hashing = 1;
            r->key_hash = FNV_OFFSET;
            r->key_len = 0;
            return;
        }
        note_index(r);
        r->str_active = 0;
        for (i = 0; i < r->npaths; i++)
            if (match(r, &r->paths[i])) r->str_active |= (uint16_t)(1u << i);
        break;

    case MA_JEV_STR_DATA:
        if (r->hashing) {
            uint32_t k;
            for (k = 0; k < ev->len; k++) {
                r->key_hash ^= ev->data[k];
                r->key_hash *= FNV_PRIME;
            }
            r->key_len += ev->len;
        }
        break;

    case MA_JEV_STR_END:
        if (ev->flags & MA_JF_KEY) {
            if (r->depth) {
                uint8_t t = r->depth - 1;
                r->frames[t].key_hash = r->key_hash;
                r->frames[t].key_len = r->key_len;
                r->frames[t].key_valid = 1;
            }
            r->hashing = 0;
            return;
        }
        break;

    default: /* NUMBER / TRUE / FALSE / NULL: single value event */
        note_index(r);
        for (i = 0; i < r->npaths; i++)
            if (match(r, &r->paths[i]))
                r->paths[i].sink(r->paths[i].user, ev);
        return;
    }

    /* string value events: forward to active paths */
    {
        uint16_t mask = r->str_active;
        while (mask) {
            i = 0;
            while (!(mask & 1u)) { mask >>= 1; i++; }
            mask &= (uint16_t)(mask - 1u);
            r->paths[i].sink(r->paths[i].user, ev);
        }
        if (ev->type == MA_JEV_STR_END) r->str_active = 0;
    }
}
