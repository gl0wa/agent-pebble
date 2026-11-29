/*
 * Internal UI interfaces shared by the screen modules. Everything runs on the LVGL thread.
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include "lvgl.h"
#include "pa_config.h"
#include "pa_model.h"
#include "pa_theme.h"
#include "pebble_hal.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { PA_PAGE_HOME = 0, PA_PAGE_TASKS, PA_PAGE_QUOTAS, PA_PAGE_COUNT };

#define PA_MAX_SATS 8
#define PA_MAX_RINGS 4

typedef struct {
    lv_obj_t *tile;
    lv_obj_t *bezel;                     /* quota rings, pre-rendered (opaque RGB565 canvas) */
    lv_draw_buf_t *bezel_buf;
    lv_obj_t *orb_cv;                    /* orb body, pre-rendered per mood (ARGB8888) */
    lv_draw_buf_t *orb_buf[PA_MOOD_COUNT];
    lv_obj_t *top;
    lv_obj_t *orb_box;
    lv_obj_t *halo[2];
    lv_obj_t *ripple[2];
    lv_obj_t *orb;
    lv_obj_t *eye[2];
    lv_obj_t *smile[2];
    lv_obj_t *sats[PA_MAX_SATS];
    lv_obj_t *scan;
    lv_obj_t *badge, *badge_lbl;
    lv_obj_t *head_row, *head_num, *head_word;
    lv_obj_t *sub, *third;
    char sat_provider[PA_MAX_SATS][PA_PROVIDER_SZ];
    uint8_t n_sats;
    bool sat_front[PA_MAX_SATS];
    pa_mood_t mood;      /* steady state from the model */
    pa_mood_t flash;     /* transient override (error flash, completion) */
    pa_mood_t shown;     /* mood currently applied to the orb */
    uint32_t flash_until;
    uint32_t ripple_t0[2];
    lv_color_t ripple_col;
    uint8_t attention;
} pa_home_t;

typedef struct {
    lv_obj_t *root, *dot, *title, *meta, *chip, *chip_lbl;
    int8_t task; /* model index, -1 = unused */
    bool child;
} pa_row_t;

typedef struct {
    lv_obj_t *tile, *header, *list, *empty;
    pa_row_t rows[PA_MAX_TASKS];
    uint8_t order[PA_MAX_TASKS];
    uint8_t n;
} pa_tasks_t;

typedef struct {
    lv_obj_t *root, *ring, *chip, *chip_lbl, *title, *meta, *elapsed, *elapsed_cap, *progress, *req_box, *req_lbl,
        *children, *hint;
    lv_obj_t *comet[3]; /* head + tail dots circling the ring while running (small redraws) */
    char task_id[PA_ID_SZ];
    bool open;
} pa_detail_t;

typedef struct {
    lv_obj_t *card, *dot, *name, *status;
    lv_obj_t *arc[2], *pct[2], *cap[2], *rst[2];
} pa_qcard_t;

typedef struct {
    lv_obj_t *tile, *header, *list, *empty;
    pa_qcard_t cards[PA_MAX_QUOTAS];
} pa_quotas_t;

typedef struct {
    lv_obj_t *root, *ring, *disc, *pulse, *icon, *kind, *title, *text, *hint;
    bool shown;
    bool sticky;
    uint32_t shown_at;
    pa_notify_t cur;
    lv_color_t col;
    /* OTA */
    lv_obj_t *ota, *ota_arc, *ota_pct, *ota_lbl;
} pa_overlay_t;

typedef struct {
    const pebble_hal_t *hal;
    lv_display_t *disp;
    lv_obj_t *scr, *root, *tv, *dots[PA_PAGE_COUNT], *status, *status_dot, *status_lbl;
    pa_model_t model;
    pa_config_t cfg;
    pa_layout_t L;
    pa_home_t home;
    pa_tasks_t tasks;
    pa_detail_t detail;
    pa_quotas_t quotas;
    pa_overlay_t ov;
    lv_timer_t *anim_timer, *sec_timer;
    uint8_t page;
    bool dimmed, off;
    uint8_t shift_idx;
    uint32_t last_shift_ms, last_status_ms;
    uint32_t touch_log_ms; /* last touch `log` frame (rate limit) */
} pa_app_t;

extern pa_app_t g_pa;

/* Helpers (pa_ui.c) */
uint32_t pa_ms(void);
int64_t pa_now(void);
lv_obj_t *pa_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color);
void pa_label_set(lv_obj_t *lbl, const char *utf8); /* sanitises for the label's font */
void pa_label_oneline(lv_obj_t *lbl, int32_t w);     /* fixed width, one line, ellipsis */
void pa_fade_list(lv_obj_t *list);                  /* round: fade children near the top/bottom edge */
#define PA_SEP " \xE2\x80\xA2 "                    /* bullet separator (in the built-in fonts) */
lv_obj_t *pa_box(lv_obj_t *parent);                 /* plain, non-scrollable container */
lv_obj_t *pa_circle(lv_obj_t *parent, int32_t d, lv_color_t c);
void pa_send(const char *json, size_t len);
void pa_ui_wake(void);
void pa_ui_create(void);
void pa_ui_sync(void); /* apply model changes to the screens */
void pa_ui_show_page(uint8_t page, bool anim);

/* Screens */
void pa_home_create(lv_obj_t *tile);
void pa_home_refresh(uint32_t changes, const pa_transitions_t *tr);
void pa_home_anim(uint32_t ms);
void pa_home_tick(void);

void pa_tasks_create(lv_obj_t *tile);
void pa_tasks_refresh(void);
void pa_tasks_tick(void);

void pa_detail_create(lv_obj_t *parent);
void pa_detail_open(const char *task_id);
void pa_detail_close(void);
void pa_detail_refresh(void);
void pa_detail_anim(uint32_t ms);

void pa_quotas_create(lv_obj_t *tile);
void pa_quotas_refresh(void);

void pa_overlay_create(void);
void pa_overlay_refresh(void);      /* show the head of the notification queue */
void pa_overlay_dismiss(bool user);
void pa_overlay_anim(uint32_t ms);
void pa_overlay_conn(void);         /* OTA progress overlay */

#ifdef __cplusplus
}
#endif
