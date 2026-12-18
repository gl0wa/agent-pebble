/*
 * Palette, fonts and the resolution-aware layout profile.
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include "lvgl.h"
#include "pa_model.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Neutrals. True black background (AMOLED pixels off). */
#define PA_C_BG       0x000000
#define PA_C_TEXT     0xF3F4F6
#define PA_C_TEXT2    0x9BA1AB
#define PA_C_TEXT3    0x5B616B
#define PA_C_TRACK    0x16191E
#define PA_C_SURFACE  0x0D0F12
#define PA_C_SURFACE2 0x15181D
#define PA_C_QR_LIGHT 0xE8EAED /* QR code background: scanners need dark-on-light */

/* One accent per state. */
#define PA_C_RUN   0x3FA7FF
#define PA_C_ATT   0xFFB52E
#define PA_C_ERR   0xFF4D5A
#define PA_C_OK    0x3DDC97
#define PA_C_LIMIT 0xB38CFF
#define PA_C_IDLE  0xC9CED6
#define PA_C_OFF   0x6B717B

typedef enum {
    PA_MOOD_IDLE = 0,
    PA_MOOD_RUN,
    PA_MOOD_ATT,
    PA_MOOD_ERR,
    PA_MOOD_OK,
    PA_MOOD_LIMIT,
    PA_MOOD_OFF, /* disconnected / setup */
    PA_MOOD_COUNT
} pa_mood_t;

typedef struct {
    int16_t w, h, cx, cy;
    bool round;
    /* home */
    int16_t orb_cx, orb_cy, orb_r;
    int16_t sat_rx, sat_ry;
    int16_t ring_r, ring_w, ring_step; /* outermost quota ring radius, stroke, spacing */
    int16_t ring_start, ring_sweep;    /* degrees, LVGL convention (0 = 3 o'clock, clockwise) */
    int16_t top_y, head_y, sub_y, third_y, text_w;
    int16_t dots_r;
    int16_t hdr_h;                     /* rect: global header bar height (0 on round) */                    /* page dots sit on this radius (round) or at h - dots_r (rect) */
    /* lists */
    int16_t list_top, list_bottom, list_w, row_h;
    const lv_font_t *f_huge, *f_big, *f_head, *f_mid, *f_body, *f_small, *f_tiny;
} pa_layout_t;

void pa_layout_init(pa_layout_t *L, int32_t w, int32_t h, bool round);

lv_color_t pa_mood_color(pa_mood_t m);
const lv_grad_dsc_t *pa_mood_grad(pa_mood_t m);
lv_color_t pa_phase_color(pa_phase_t p);
const char *pa_request_title(const pa_task_t *t);
const char *pa_request_label(const pa_task_t *t);
const char *pa_request_prompt(const pa_task_t *t);
const char *pa_request_instruction(const pa_task_t *t);
const char *pa_phase_label(pa_phase_t p);
lv_color_t pa_level_color(pa_level_t l, pa_nkind_t k);

lv_color_t pa_provider_color(const char *provider);
/* "claude" -> "Claude"; unknown/empty -> "Agent". */
void pa_provider_name(char *dst, size_t n, const char *provider);
/* Colour for a quota usage: provider colour normally, amber/red when nearly used up. */
lv_color_t pa_usage_color(const char *provider, int used);

/* Copy `src` for display with `font`: code points the font lacks become ASCII look-alikes
 * (… → ..., ’ → ', é → e) or are dropped, so no placeholder boxes are drawn. */
void pa_text_for_font(char *dst, size_t n, const char *src, const lv_font_t *font);

#ifdef __cplusplus
}
#endif
