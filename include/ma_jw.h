/* ma_jw.h - reusable resumable JSON writer over a ma_fifo.
 * Shared by the protocol request builders. Each string/raw emit uses an
 * explicit cursor so a FIFO-full pause never splits an escape sequence. */
#ifndef MA_JW_H
#define MA_JW_H

#include "ma_buf.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { ma_fifo *out; } ma_jw;

void ma_jw_init(ma_jw *w, ma_fifo *out);
/* atomic literal; 1=ok 0=FIFO full (retry) */
int  ma_jw_lit(ma_jw *w, const char *s);
/* raw span with cursor; 1=done 0=partial/full */
int  ma_jw_raw(ma_jw *w, const uint8_t *s, uint32_t len, uint32_t *pos);
/* quoted+escaped string with cursor (0=open quote,1..len=bytes,len+1=close) */
int  ma_jw_quoted(ma_jw *w, const uint8_t *s, uint32_t len, uint32_t *pos);
/* integer (atomic, small) */
int  ma_jw_int(ma_jw *w, int64_t v);

#ifdef __cplusplus
}
#endif
#endif
