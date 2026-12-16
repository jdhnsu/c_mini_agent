/*
 * ma_fast.h - dedicated OpenAI chat-completion chunk extractor.
 *
 * The hot path of the agent: each SSE data line is a COMPLETE JSON chunk,
 * so we can scan it with a schema-directed, single-pass, zero-copy scanner
 * instead of a generic tokenizer + router:
 *   - SWAR (word-at-a-time) string scanning: 4/8 bytes per iteration
 *   - unknown subtrees are skipped, never tokenized or hashed
 *   - escape-free strings are delivered as zero-copy spans
 *   - no events, no callbacks except the extracted fields themselves
 * On ANY anomaly it returns -1 and the caller falls back to the generic
 * streaming parser (ma_json + ma_route), so correctness never depends on
 * the fast path.
 */
#ifndef MA_FAST_H
#define MA_FAST_H

#include "ma_sse.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Returns 0 = extracted OK, -1 = fall back to generic parser (nothing was
 * emitted yet), -2 = malformed AFTER partial extraction (do NOT re-parse,
 * report error; some events were already delivered). */
int ma_fast_chunk(const uint8_t *json, uint32_t len,
                  const ma_sse_cb *cb, void *user, int32_t *cur_tc);

#ifdef __cplusplus
}
#endif
#endif
