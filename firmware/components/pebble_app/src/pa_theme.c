/* SPDX-License-Identifier: MIT */
#include "pa_theme.h"

#include <ctype.h>
#include <string.h>

#include "pa_util.h"

void pa_layout_init(pa_layout_t *L, int32_t w, int32_t h, bool round)
{
    memset(L, 0, sizeof(*L));
    L->w = (int16_t)w;
    L->h = (int16_t)h;
    L->cx = (int16_t)(w / 2);
    L->cy = (int16_t)(h / 2);
    L->round = round;
    int32_t m = w < h ? w : h;

    if (m >= 400) {
        L->f_huge = &lv_font_montserrat_48;
        L->f_big = &lv_font_montserrat_32;
        L->f_head = &lv_font_montserrat_28;
        L->f_mid = &lv_font_montserrat_24;
        L->f_body = &lv_font_montserrat_20;
        L->f_small = &lv_font_montserrat_16;
        L->f_tiny = &lv_font_montserrat_14;
    } else {
        L->f_huge = &lv_font_montserrat_32;
        L->f_big = &lv_font_montserrat_24;
        L->f_head = &lv_font_montserrat_20;
        L->f_mid = &lv_font_montserrat_20;
        L->f_body = &lv_font_montserrat_16;
        L->f_small = &lv_font_montserrat_14;
        L->f_tiny = &lv_font_montserrat_14;
    }

    if (round) {
        /* Everything is placed relative to the circle; numbers tuned for 466 and scaled. */
        L->orb_cx = L->cx;
        L->orb_cy = (int16_t)(h * 190 / 466);
        L->orb_r = (int16_t)(m * 58 / 466);
        L->sat_rx = (int16_t)(L->orb_r + m * 44 / 466);
        L->sat_ry = (int16_t)(L->sat_rx * 30 / 100);
        L->ring_r = (int16_t)(m / 2 - 6);
        L->ring_w = (int16_t)(m >= 400 ? 6 : 4);
        L->ring_step = (int16_t)(L->ring_w + 5);
        L->ring_start = 135;
        L->ring_sweep = 270;
        L->top_y = (int16_t)(h * 74 / 466);
        L->head_y = (int16_t)(h * 300 / 466);
        L->sub_y = (int16_t)(h * 352 / 466);
        L->third_y = (int16_t)(h * 384 / 466);
        L->text_w = (int16_t)(m * 300 / 466);
        L->dots_r = (int16_t)(m / 2 - 22);
        L->list_top = (int16_t)(h * 84 / 466);
        L->list_bottom = (int16_t)(h * 50 / 466);
        L->list_w = (int16_t)(m * 352 / 466);
        L->row_h = (int16_t)(m >= 400 ? 64 : 48);
    } else {
        /* Rect: header bar, compact orb + headline, task rows and quota bars (pa_ui_home.c). */
        L->orb_r = 22;
        L->orb_cx = 48;
        L->orb_cy = 70;
        L->sat_rx = (int16_t)(L->orb_r + 13);
        L->sat_ry = (int16_t)(L->sat_rx * 30 / 100);
        L->ring_r = (int16_t)(L->orb_r + 18);
        L->ring_w = 4;
        L->ring_step = 8;
        L->ring_start = 135;
        L->ring_sweep = 270;
        L->top_y = 14;
        L->head_y = 58;
        L->sub_y = 77;
        L->third_y = 150;
        L->text_w = (int16_t)(w - 88 - 10);
        L->dots_r = 7;
        L->hdr_h = 30;
        L->list_top = 36;
        L->list_bottom = 16;
        L->list_w = (int16_t)(w - 16);
        L->row_h = 46;
    }
}

lv_color_t pa_mood_color(pa_mood_t m)
{
    static const uint32_t c[PA_MOOD_COUNT] = {PA_C_IDLE, PA_C_RUN, PA_C_ATT, PA_C_ERR, PA_C_OK, PA_C_LIMIT, PA_C_OFF};
    return lv_color_hex(c[(unsigned)m < PA_MOOD_COUNT ? m : 0]);
}

const lv_grad_dsc_t *pa_mood_grad(pa_mood_t m)
{
    /* highlight, body, rim — a lit stone */
    static const uint32_t stops[PA_MOOD_COUNT][3] = {
        {0xF4F6FA, 0x9EA5B1, 0x2E333B}, /* idle: pale pebble */
        {0xA8DBFF, 0x2F8FEA, 0x0A2A5C}, /* run */
        {0xFFE3A3, 0xF5A623, 0x5C3300}, /* attention */
        {0xFFB0B5, 0xF0404D, 0x5A0B12}, /* error */
        {0xB5F7D9, 0x2CC587, 0x07452B}, /* ok */
        {0xE2D4FF, 0x9A6FF0, 0x2E1867}, /* limited */
        {0x8A9099, 0x4A5059, 0x16191D}, /* off */
    };
    static lv_grad_dsc_t g[PA_MOOD_COUNT];
    static bool inited;
    if (!inited) {
        static const uint8_t fracs[3] = {0, 150, 255};
        for (int i = 0; i < PA_MOOD_COUNT; i++) {
            lv_color_t cols[3] = {lv_color_hex(stops[i][0]), lv_color_hex(stops[i][1]), lv_color_hex(stops[i][2])};
            lv_grad_init_stops(&g[i], cols, NULL, fracs, 3);
            /* Light from the upper left; the end circle reaches the far rim. */
            lv_grad_radial_init(&g[i], LV_PCT(38), LV_PCT(32), LV_PCT(100), LV_PCT(92), LV_GRAD_EXTEND_PAD);
        }
        inited = true;
    }
    return &g[(unsigned)m < PA_MOOD_COUNT ? m : 0];
}

lv_color_t pa_phase_color(pa_phase_t p)
{
    switch (p) {
    case PA_PHASE_RUNNING:
    case PA_PHASE_STARTING:
        return lv_color_hex(PA_C_RUN);
    case PA_PHASE_QUEUED:
        return lv_color_hex(0x7C8DA6);
    case PA_PHASE_WAITING_APPROVAL:
    case PA_PHASE_WAITING_INPUT:
        return lv_color_hex(PA_C_ATT);
    case PA_PHASE_LIMITED:
        return lv_color_hex(PA_C_LIMIT);
    case PA_PHASE_COMPLETED:
        return lv_color_hex(PA_C_OK);
    case PA_PHASE_FAILED:
        return lv_color_hex(PA_C_ERR);
    case PA_PHASE_INTERRUPTED:
    case PA_PHASE_IDLE:
    default:
        return lv_color_hex(PA_C_OFF);
    }
}

static bool approval(const pa_task_t *t)
{
    return t->req_kind == PA_REQ_APPROVAL ||
           (t->req_kind == PA_REQ_NONE && t->phase == PA_PHASE_WAITING_APPROVAL);
}

const char *pa_request_title(const pa_task_t *t)
{
    return t->req_kind == PA_REQ_AUTH ? "Sign-in needed" : approval(t) ? "Approval request" : "Your reply needed";
}

const char *pa_request_label(const pa_task_t *t)
{
    return t->req_kind == PA_REQ_AUTH ? "SIGN IN" : approval(t) ? "REVIEW" : "ANSWER";
}

const char *pa_request_prompt(const pa_task_t *t)
{
    const char *s = t->req_summary;
    if (!s[0] || !strcmp(s, "Input needed") || !strcmp(s, "Approval needed") || !strcmp(s, "Sign-in needed")) {
        return t->req_detail;
    }
    return s;
}

const char *pa_request_instruction(const pa_task_t *t)
{
    if (t->req_kind == PA_REQ_AUTH) {
        return "Sign in on your computer";
    }
    return approval(t) ? "Review on your computer" : "Reply on your computer";
}

const char *pa_phase_label(pa_phase_t p)
{
    static const char *const names[PA_PHASE_COUNT] = {
        "IDLE", "QUEUED", "STARTING", "RUNNING", "APPROVE", "INPUT", "LIMITED", "DONE", "FAILED", "STOPPED",
    };
    return (unsigned)p < PA_PHASE_COUNT ? names[p] : "IDLE";
}

lv_color_t pa_level_color(pa_level_t l, pa_nkind_t k)
{
    if (k == PA_NK_COMPLETED) {
        return lv_color_hex(PA_C_OK);
    }
    if (k == PA_NK_LIMITED) {
        return lv_color_hex(PA_C_LIMIT);
    }
    if (l == PA_LEVEL_ERROR || k == PA_NK_FAILED) {
        return lv_color_hex(PA_C_ERR);
    }
    if (l == PA_LEVEL_ATTENTION || k == PA_NK_NEEDS_APPROVAL || k == PA_NK_NEEDS_INPUT) {
        return lv_color_hex(PA_C_ATT);
    }
    return lv_color_hex(PA_C_RUN);
}

typedef struct {
    const char *id;
    const char *name;
    uint32_t color;
} pa_provider_t;

/* Identity is a colour + a word, never a logo. */
static const pa_provider_t k_providers[] = {
    {"claude", "Claude", 0xE8865E},
    {"codex", "Codex", 0xE6EAF0},
    {"opencode", "OpenCode", 0x2DD4BF},
    {"gemini", "Gemini", 0x8AB4F8},
    {"cursor", "Cursor", 0xB8BDC6},
    {"copilot", "Copilot", 0xD08CFF},
};

static const uint32_t k_fallback[] = {0xF472B6, 0xA3E635, 0x60A5FA, 0xFBBF24, 0x22D3EE};

static const pa_provider_t *find_provider(const char *id)
{
    for (size_t i = 0; id && i < sizeof(k_providers) / sizeof(k_providers[0]); i++) {
        if (strcmp(k_providers[i].id, id) == 0) {
            return &k_providers[i];
        }
    }
    return NULL;
}

lv_color_t pa_provider_color(const char *provider)
{
    const pa_provider_t *p = find_provider(provider);
    if (p) {
        return lv_color_hex(p->color);
    }
    uint32_t h = 5381;
    for (const char *s = provider; s && *s; s++) {
        h = h * 33u + (unsigned char)*s;
    }
    return lv_color_hex(k_fallback[h % (sizeof(k_fallback) / sizeof(k_fallback[0]))]);
}

void pa_provider_name(char *dst, size_t n, const char *provider)
{
    const pa_provider_t *p = find_provider(provider);
    if (p) {
        pa_strlcpy_utf8(dst, p->name, n);
    } else if (provider && provider[0]) {
        pa_strlcpy_utf8(dst, provider, n);
        if (n > 0 && dst[0] >= 'a' && dst[0] <= 'z') {
            dst[0] = (char)(dst[0] - 'a' + 'A');
        }
    } else {
        pa_strlcpy_utf8(dst, "Agent", n);
    }
}

lv_color_t pa_usage_color(const char *provider, int used)
{
    if (used >= 90) {
        return lv_color_hex(PA_C_ERR);
    }
    if (used >= 75) {
        return lv_color_hex(PA_C_ATT);
    }
    return pa_provider_color(provider);
}

/* Look-alikes for common punctuation and Latin letters missing from the built-in fonts. */
static const char *ascii_fallback(uint32_t cp)
{
    switch (cp) {
    case 0x2026: return "...";
    case 0x2018: case 0x2019: case 0x201A: case 0x2032: return "'";
    case 0x201C: case 0x201D: case 0x201E: case 0x2033: return "\"";
    case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2212: return "-";
    case 0x2014: case 0x2015: return "-";
    case 0x00A0: case 0x2002: case 0x2003: case 0x2009: case 0x202F: return " ";
    case 0x2022: case 0x00B7: case 0x2027: return "-";
    case 0x2192: return "->";
    case 0x2190: return "<-";
    case 0x00D7: return "x";
    case 0x00DF: return "ss";
    case 0x00E6: return "ae";
    case 0x00C6: return "AE";
    case 0x0153: return "oe";
    case 0x0152: return "OE";
    case 0x00F8: return "o";
    case 0x00D8: return "O";
    case 0x0142: return "l";
    case 0x0141: return "L";
    case 0x0111: return "d";
    case 0x0110: return "D";
    default: break;
    }
    /* Latin-1 Supplement and Latin Extended-A letters → base letter. */
    static const char lat1[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty";
    if (cp >= 0xC0 && cp <= 0xFF) {
        static char one[2];
        one[0] = lat1[cp - 0xC0];
        one[1] = 0;
        return one;
    }
    static const char extA[] = "AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiJjJjKkkLlLlLlLlLlNnNnNnnNnOoOoOoOoRrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";
    if (cp >= 0x100 && cp <= 0x17F && (cp - 0x100) < sizeof(extA) - 1) {
        static char one2[2];
        one2[0] = extA[cp - 0x100];
        one2[1] = 0;
        return one2;
    }
    return NULL;
}

void pa_text_for_font(char *dst, size_t n, const char *src, const lv_font_t *font)
{
    size_t o = 0;
    if (n == 0) {
        return;
    }
    bool last_space = false;
    while (src && *src) {
        uint32_t cp;
        size_t len = pa_utf8_next(src, &cp);
        const char *rep = NULL;
        size_t rl = 0;
        lv_font_glyph_dsc_t g;
        if (cp < 0x80 || (font && lv_font_get_glyph_dsc(font, &g, cp, 0))) {
            rep = src;
            rl = len;
        } else if ((rep = ascii_fallback(cp)) != NULL) {
            rl = strlen(rep);
        } else if (!last_space && o > 0) {
            /* Unknown symbol (emoji, CJK…): collapse to a single space rather than a box. */
            rep = " ";
            rl = 1;
        }
        if (rl) {
            if (o + rl >= n) {
                break;
            }
            memcpy(dst + o, rep, rl);
            o += rl;
            last_space = (rl == 1 && rep[0] == ' ');
        }
        src += len;
    }
    /* trim trailing space */
    while (o > 0 && dst[o - 1] == ' ') {
        o--;
    }
    dst[o] = '\0';
}
