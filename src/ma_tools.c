/* ma_tools.c - static registry lookup. */
#include "ma_tools.h"
#include <string.h>

const ma_tool_def *ma_tools_find(const ma_tools *t, const uint8_t *name, uint32_t len)
{
    uint32_t i;
    for (i = 0; i < t->count; i++) {
        const ma_tool_def *d = &t->defs[i];
        if (strlen(d->name) == len && memcmp(d->name, name, len) == 0)
            return d;
    }
    return NULL;
}
