/* compat/ma_req_prov.c - resumable Anthropic / Gemini request builders.
 * Walk the context window and emit provider wire format into a->req using the
 * shared ma_jw writer and the a->b cursor. No full request materialized. */
#include "ma_prov.h"
#include "ma_jw.h"
#include <string.h>

#define JL(s)        do { if (!ma_jw_lit(&w, (s))) return MA_AGAIN; } while (0)
#define JQ(ptr, len) do { if (!ma_jw_quoted(&w, (ptr), (len), &a->b.pos)) return MA_AGAIN; a->b.pos = 0; } while (0)
#define JR(ptr, len) do { if (!ma_jw_raw(&w, (ptr), (len), &a->b.pos)) return MA_AGAIN; a->b.pos = 0; } while (0)
#define JI(v)        do { if (!ma_jw_int(&w, (v))) return MA_AGAIN; } while (0)

/* find a tool name by its call id within the window (for Gemini) */
static const ma_tc_ref *find_tc_by_id(ma_ctx *c, const uint8_t *id, uint32_t id_len)
{
    uint32_t i;
    for (i = 0; i < c->count; i++) {
        const ma_msg *m = ma_ctx_at_c(c, i);
        uint8_t k;
        if (m->role != MA_ROLE_ASSISTANT) continue;
        for (k = 0; k < m->tc_count; k++)
            if (m->tc[k].id_len == id_len &&
                memcmp(c->arena.buf + m->tc[k].id_off, id, id_len) == 0)
                return &m->tc[k];
    }
    return NULL;
}

/* ============================== ANTHROPIC ============================== */
ma_status ma_req_anthropic(ma_agent *a)
{
    ma_jw w;
    const uint8_t *text = a->ctx.arena.buf;
    ma_jw_init(&w, &a->req);

    for (;;) {
        const ma_msg *m;
        switch (a->b.phase) {
        case 0: JL("{\"model\":"); a->b.phase = 1; break;
        case 1: JQ((const uint8_t *)a->model, (uint32_t)strlen(a->model));
                a->b.phase = 2; break;
        case 2: JL(",\"max_tokens\":"); JI(a->max_tokens);
                JL(",\"stream\":true"); a->b.phase = 3; break;
        case 3:
            if (a->ctx.sys_len) {
                JL(",\"system\":");
                JQ(a->ctx.sys, a->ctx.sys_len);
            }
            JL(",\"messages\":[");
            a->b.phase = 4; a->b.sub = 0; a->b.mi = 0; a->b.tc = 0;
            break;

        case 4: /* message loop */
            if (a->b.mi == a->ctx.count) { a->b.phase = 5; a->b.sub = 0; a->b.ti = 0; break; }
            m = ma_ctx_at_c(&a->ctx, a->b.mi);
            switch (a->b.sub) {
            case 0:
                if (a->b.mi > 0) JL(",");
                a->b.sub = m->role == MA_ROLE_USER ? 10 :
                           m->role == MA_ROLE_TOOL ? 40 : 20;
                a->b.tc = 0;
                break;
            /* USER */
            case 10: JL("{\"role\":\"user\",\"content\":"); a->b.sub = 11; break;
            case 11: JQ(text + m->content_off, m->content_len); a->b.sub = 12; break;
            case 12: JL("}"); goto next;
            /* ASSISTANT: content array of text + tool_use blocks */
            case 20: JL("{\"role\":\"assistant\",\"content\":["); a->b.sub = 21; break;
            case 21:
                if (m->content_len) { JL("{\"type\":\"text\",\"text\":"); a->b.sub = 22; }
                else a->b.sub = 24;
                break;
            case 22: JQ(text + m->content_off, m->content_len); a->b.sub = 23; break;
            case 23: JL("}"); a->b.sub = 24; break;
            case 24:
                if (a->b.tc >= m->tc_count) {
                    a->b.sub = 32;
                    break;
                }
                if (a->b.tc > 0 || m->content_len) JL(",");
                a->b.sub = 25;
                break;
            case 25: JL("{\"type\":\"tool_use\",\"id\":"); a->b.sub = 26; break;
            case 26: JQ(text + m->tc[a->b.tc].id_off, m->tc[a->b.tc].id_len); a->b.sub = 27; break;
            case 27: JL(",\"name\":"); a->b.sub = 28; break;
            case 28: JQ(text + m->tc[a->b.tc].name_off, m->tc[a->b.tc].name_len); a->b.sub = 29; break;
            case 29: JL(",\"input\":"); a->b.sub = 30; break;
            case 30:
                if (m->tc[a->b.tc].args_len) JR(text + m->tc[a->b.tc].args_off, m->tc[a->b.tc].args_len);
                else JL("{}");
                a->b.sub = 31;
                break;
            case 31:
                JL("}");
                a->b.tc++;
                a->b.sub = a->b.tc < m->tc_count ? 24 : 32;
                break;
            case 32: JL("]}"); goto next;
            /* TOOL: group consecutive into one user message of tool_result */
            case 40: JL("{\"role\":\"user\",\"content\":["); a->b.sub = 41; break;
            case 41: JL("{\"type\":\"tool_result\",\"tool_use_id\":"); a->b.sub = 42; break;
            case 42: JQ(text + m->tid_off, m->tid_len); a->b.sub = 43; break;
            case 43: JL(",\"content\":"); a->b.sub = 44; break;
            case 44: JQ(text + m->content_off, m->content_len); a->b.sub = 45; break;
            case 45: JL("}"); a->b.sub = 46; break;
            case 46:
                if (a->b.mi + 1 < a->ctx.count &&
                    ma_ctx_at_c(&a->ctx, a->b.mi + 1)->role == MA_ROLE_TOOL) {
                    JL(",");
                    a->b.mi++;
                    a->b.sub = 41;
                } else {
                    JL("]}");
                    goto next;
                }
                break;
            default: return MA_ERR_STATE;
            }
            break;
        next:
            a->b.mi++;
            a->b.sub = 0;
            a->b.pos = 0;
            break;

        case 5: /* tools */
            if (a->b.sub == 0) {
                JL("]");
                if (a->tools.count == 0) { a->b.phase = 6; break; }
                JL(",\"tools\":[");
                a->b.sub = 1;
            } else if (a->b.sub == 1) {
                if (a->b.ti > 0) JL(",");
                JL("{\"name\":");
                a->b.sub = 2;
            } else if (a->b.sub == 2) {
                JQ((const uint8_t *)a->tools.defs[a->b.ti].name,
                   (uint32_t)strlen(a->tools.defs[a->b.ti].name));
                JL(",\"description\":");
                a->b.sub = 3;
            } else if (a->b.sub == 3) {
                JQ((const uint8_t *)a->tools.defs[a->b.ti].description,
                   (uint32_t)strlen(a->tools.defs[a->b.ti].description));
                JL(",\"input_schema\":");
                a->b.slen = (uint32_t)strlen(a->tools.defs[a->b.ti].schema);
                a->b.sub = 4;
            } else if (a->b.sub == 4) {
                JR((const uint8_t *)a->tools.defs[a->b.ti].schema, a->b.slen);
                JL("}");
                a->b.ti++;
                a->b.sub = a->b.ti == a->tools.count ? 5 : 1;
            } else { /* sub 5 */
                JL("]");
                a->b.phase = 6;
            }
            break;

        case 6: JL("}"); a->b.phase = 7; return MA_OK;
        default: return MA_OK;
        }
    }
}

/* =============================== GEMINI ================================ */
ma_status ma_req_gemini(ma_agent *a)
{
    ma_jw w;
    const uint8_t *text = a->ctx.arena.buf;
    ma_jw_init(&w, &a->req);

    for (;;) {
        const ma_msg *m;
        switch (a->b.phase) {
        case 0: JL("{\"contents\":["); a->b.phase = 1; a->b.sub = 0; a->b.mi = 0; break;

        case 1: /* contents loop */
            if (a->b.mi == a->ctx.count) { a->b.phase = 2; a->b.sub = 0; break; }
            m = ma_ctx_at_c(&a->ctx, a->b.mi);
            switch (a->b.sub) {
            case 0:
                if (a->b.mi > 0) JL(",");
                a->b.sub = m->role == MA_ROLE_USER ? 10 :
                           m->role == MA_ROLE_TOOL ? 40 : 20;
                a->b.tc = 0;
                break;
            /* USER: parts:[{text}] */
            case 10: JL("{\"role\":\"user\",\"parts\":[{\"text\":"); a->b.sub = 11; break;
            case 11: JQ(text + m->content_off, m->content_len); a->b.sub = 12; break;
            case 12: JL("}]}"); goto gnext;
            /* ASSISTANT (model): parts:[{text}? , {functionCall}*] */
            case 20: JL("{\"role\":\"model\",\"parts\":["); a->b.sub = 21; break;
            case 21:
                if (m->content_len) { JL("{\"text\":"); a->b.sub = 22; }
                else a->b.sub = 24;
                break;
            case 22: JQ(text + m->content_off, m->content_len); a->b.sub = 23; break;
            case 23: JL("}"); a->b.sub = 24; break;
            case 24:
                if (a->b.tc >= m->tc_count) {
                    a->b.sub = 27;
                    break;
                }
                if (a->b.tc > 0 || m->content_len) JL(",");
                JL("{\"functionCall\":{\"name\":");
                a->b.sub = 25;
                break;
            case 25: JQ(text + m->tc[a->b.tc].name_off, m->tc[a->b.tc].name_len);
                     JL(",\"args\":"); a->b.sub = 26; break;
            case 26:
                if (m->tc[a->b.tc].args_len) JR(text + m->tc[a->b.tc].args_off, m->tc[a->b.tc].args_len);
                else JL("{}");
                JL("}}");
                a->b.tc++;
                a->b.sub = a->b.tc < m->tc_count ? 24 : 27;
                break;
            case 27: JL("]}"); goto gnext;
            /* TOOL: user parts:[{functionResponse}] grouped */
            case 40: JL("{\"role\":\"user\",\"parts\":["); a->b.sub = 41; break;
            case 41: {
                const ma_tc_ref *tc = find_tc_by_id(&a->ctx, text + m->tid_off, m->tid_len);
                JL("{\"functionResponse\":{\"name\":");
                if (tc) JQ(text + tc->name_off, tc->name_len);
                else JQ((const uint8_t *)"tool", 4);
                JL(",\"response\":{\"content\":");
                a->b.sub = 42;
                break;
            }
            case 42: JQ(text + m->content_off, m->content_len); a->b.sub = 43; break;
            case 43: JL("}}}"); a->b.sub = 44; break;
            case 44:
                if (a->b.mi + 1 < a->ctx.count &&
                    ma_ctx_at_c(&a->ctx, a->b.mi + 1)->role == MA_ROLE_TOOL) {
                    JL(",");
                    a->b.mi++;
                    a->b.sub = 41;
                } else {
                    JL("]}");
                    goto gnext;
                }
                break;
            default: return MA_ERR_STATE;
            }
            break;
        gnext:
            a->b.mi++;
            a->b.sub = 0;
            a->b.pos = 0;
            break;

        case 2: /* systemInstruction */
            if (a->ctx.sys_len) {
                JL("],\"systemInstruction\":{\"parts\":[{\"text\":");
                JQ(a->ctx.sys, a->ctx.sys_len);
                JL("}]}");
            } else {
                JL("]");
            }
            a->b.phase = 3; a->b.sub = 0; a->b.ti = 0;
            break;

        case 3: /* tools.functionDeclarations */
            if (a->tools.count == 0) { a->b.phase = 4; break; }
            if (a->b.sub == 0) { JL(",\"tools\":[{\"functionDeclarations\":["); a->b.sub = 1; }
            else if (a->b.sub == 1) {
                if (a->b.ti > 0) JL(",");
                JL("{\"name\":");
                a->b.sub = 2;
            } else if (a->b.sub == 2) {
                JQ((const uint8_t *)a->tools.defs[a->b.ti].name,
                   (uint32_t)strlen(a->tools.defs[a->b.ti].name));
                JL(",\"description\":");
                a->b.sub = 3;
            } else if (a->b.sub == 3) {
                JQ((const uint8_t *)a->tools.defs[a->b.ti].description,
                   (uint32_t)strlen(a->tools.defs[a->b.ti].description));
                JL(",\"parameters\":");
                a->b.slen = (uint32_t)strlen(a->tools.defs[a->b.ti].schema);
                a->b.sub = 4;
            } else if (a->b.sub == 4) {
                JR((const uint8_t *)a->tools.defs[a->b.ti].schema, a->b.slen);
                JL("}");
                a->b.ti++;
                a->b.sub = a->b.ti == a->tools.count ? 5 : 1;
            } else {
                JL("]}]");
                a->b.phase = 4;
            }
            break;

        case 4: JL(",\"generationConfig\":{\"maxOutputTokens\":"); JI(a->max_tokens);
                JL("}}"); a->b.phase = 5; return MA_OK;
        default: return MA_OK;
        }
    }
}
