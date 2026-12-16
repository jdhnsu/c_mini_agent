/*
 * ma_route.h - zero-copy path matcher on top of ma_json events.
 *
 * A path is a sequence of steps selecting a value inside the JSON document:
 *   KEY("choices") INDEX(0|ANY) KEY("delta") KEY("content")
 * When the parser reaches a value whose full container path equals a
 * registered path, the value's events are forwarded to that path's sink.
 * Matching is O(paths * depth) per value-start event with 32-bit FNV key
 * hashes + length check (no string compares on the hot path, no allocation).
 */
#ifndef MA_ROUTE_H
#define MA_ROUTE_H

#include "ma_json.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MA_ROUTE_MAX_PATHS 10
#define MA_ROUTE_MAX_STEPS 8

typedef enum { MA_RS_KEY = 0, MA_RS_INDEX, MA_RS_ANY_INDEX } ma_route_stepkind;

typedef struct {
    uint8_t  kind;      /* ma_route_stepkind                    */
    uint8_t  klen;      /* key length (KEY only), <= 255        */
    uint32_t hash;      /* FNV-1a of key bytes (KEY only)       */
    int32_t  index;     /* exact array index (INDEX only)       */
} ma_route_step;

typedef void (*ma_route_sink)(void *user, const ma_json_event *ev);

typedef struct {
    uint8_t       nsteps;                 /* 1..MA_ROUTE_MAX_STEPS   */
    ma_route_step steps[MA_ROUTE_MAX_STEPS];
    ma_route_sink sink;
    void         *user;
} ma_route_path;

typedef struct {
    /* config */
    const ma_route_path *paths;           /* static array, lives as long as router */
    uint8_t              npaths;          /* <= MA_ROUTE_MAX_PATHS   */
    /* runtime */
    uint8_t  depth;
    uint8_t  hashing;                     /* accumulating a key hash   */
    uint32_t key_hash;
    uint32_t key_len;
    uint16_t str_active;                  /* bitmask of paths in string */
    struct {
        uint8_t  type;                    /* 0=obj 1=arr               */
        uint8_t  key_valid;
        uint32_t key_hash;
        uint32_t key_len;
        uint32_t index;                   /* current child index (arr) */
        uint32_t count;                   /* children seen (arr)       */
    } frames[MA_MAX_DEPTH];
} ma_route;

/* FNV-1a helper for building KEY steps at compile/init time. */
uint32_t ma_fnv1a(const char *s, uint32_t len);

void ma_route_init(ma_route *r, const ma_route_path *paths, uint8_t npaths);
void ma_route_reset(ma_route *r);
/* Feed as the ma_json sink: ma_json_init(&p, ma_route_sink_fn, &router) */
void ma_route_sink_fn(void *user, const ma_json_event *ev);

#ifdef __cplusplus
}
#endif
#endif
