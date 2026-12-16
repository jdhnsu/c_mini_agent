/*
 * ma_prov.h - protocol adapters (Anthropic / Gemini) for the compat layer.
 *
 * Response side: parse provider SSE and feed the core through the normalized
 * ma_agent_on_* injection API (no canonical re-serialization / re-parse).
 * Request side: resumable builders emit provider wire format straight from the
 * context window into the request FIFO (see ma_req_prov.c).
 *
 * OpenAI / OpenAI-compatible needs no adapter: the core already speaks it.
 * The parser state is injected (pointer in ma_agent) so OpenAI-only MCU builds
 * pay nothing for it.
 */
#ifndef MA_PROV_H
#define MA_PROV_H

#include "mini_agent.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MA_PROV_PATHS 16

/* per-line interpretation state shared by the path sinks */
typedef struct ma_prov_ctx {
    ma_agent *a;
    uint8_t   protocol;
    /* short-string accumulators (acted on at STR_END) */
    char    type[24];   uint8_t type_len;     /* anthropic top-level type   */
    char    dtype[24];  uint8_t dtype_len;    /* anthropic delta.type       */
    char    cbtype[16]; uint8_t cbtype_len;   /* anthropic content_block.type*/
    char    stop[24];   uint8_t stop_len;     /* stop_reason / finishReason */
    int32_t index;                            /* anthropic block index      */
    /* anthropic tool mapping: content block index -> tool_call index */
    int8_t  tool_map[8];
    int8_t  is_tool[8];
    int32_t tool_counter;
    /* gemini */
    int32_t gem_tool_idx;
    uint8_t gem_fc_seen;                      /* functionCall in this line  */
    char    gem_fc_name[64]; uint8_t gem_fc_name_len;
    uint8_t gem_text_seen;
    uint8_t gem_finish_seen;                  /* finishReason in this line  */
} ma_prov_ctx;

typedef struct ma_pstream {
    uint8_t *line_buf;
    uint32_t line_cap, line_len;
    uint8_t  pend, err;
    uint8_t  protocol;
    ma_agent *a;
    ma_json  json;
    ma_route route;
    ma_prov_ctx ctx;
    ma_route_path paths[MA_PROV_PATHS];
} ma_pstream;

void     ma_pstream_init(ma_pstream *p, uint8_t protocol,
                         uint8_t *line_buf, uint32_t line_cap, ma_agent *a);
void     ma_pstream_reset(ma_pstream *p);
uint32_t ma_pstream_feed(ma_pstream *p, const uint8_t *data, uint32_t len);

/* ---- request builders (resumable, write into a->req) ---- */
ma_status ma_req_anthropic(ma_agent *a);
ma_status ma_req_gemini(ma_agent *a);

#ifdef __cplusplus
}
#endif
#endif
