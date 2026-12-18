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
#define PA_MAX_KIDS 8       /* subagent rows in task detail */
#define PA_HOME_ROWS 3      /* rect home: task rows */
#define PA_HOME_BARS 3      /* rect home: quota bars */
#define PA_DETAIL_DEPTH 4   /* detail back stack (parent -> child -> grandchild) */

/* Hold-to-confirm option buttons + respond status, used by task detail and the notification card. */
typedef struct {
    lv_obj_t *root, *row, *btn[PA_MAX_OPTIONS], *ring[PA_MAX_OPTIONS], *disc[PA_MAX_OPTIONS],
        *icon[PA_MAX_OPTIONS], *lbl[PA_MAX_OPTIONS];
    lv_obj_t *status, *spin, *st_icon, *st_lbl, *hint;
    char task[PA_ID_SZ], req[PA_ID_SZ], offer[PA_OFFER_SZ];
    char opt[PA_MAX_OPTIONS][PA_OPT_ID_SZ];
    char opt_label[PA_MAX_OPTIONS][PA_OPT_LABEL_SZ];
    uint8_t n;
    int8_t hold;      /* button being held, -1 = none */
    bool fired;
    uint32_t hold_t0;
    uint32_t hold_ms; /* hold-to-confirm duration (PEBBLE_CFG_HOLD_MS unless a screen overrides it) */
    int32_t bd;       /* button disc diameter (current) */
    int32_t bd_full, cell, w;
    bool no_hint;     /* the host screen shows "hold to confirm" itself (rect detail: in the header) */
    void (*on_fire)(int option); /* set: a local action instead of a bridge `respond` */
    bool custom_shown;
    uint8_t state;    /* pa_resp_state_t last rendered */
} pa_resp_ui_t;

typedef enum { PA_RESP_IDLE = 0, PA_RESP_PENDING, PA_RESP_OK, PA_RESP_ERR } pa_resp_state_t;

typedef struct {
    pa_resp_state_t state;
    char task[PA_ID_SZ], req[PA_ID_SZ], option[PA_OPT_ID_SZ], label[PA_OPT_LABEL_SZ], offer[PA_OFFER_SZ];
    char error[PA_ERR_SZ];
    uint32_t t0; /* when `state` was entered */
} pa_respond_t;

typedef enum { PA_PWR_ACTIVE = 0, PA_PWR_DIM, PA_PWR_AMBIENT, PA_PWR_OFF } pa_pwr_t;

/* Battery indicator (pa_ui_batt.c). */
typedef enum { PA_BATT_NORMAL = 0, PA_BATT_SMALL, PA_BATT_TINY } pa_batt_size_t;
typedef struct {
    lv_obj_t *root, *body, *fill, *nub, *bolt, *pct;
    int32_t inner_w;
} pa_batt_t;

/* Ambient (always-on) face on lv_layer_top. */
typedef struct {
    lv_obj_t *root, *face, *clock, *row, *run_dot, *run_lbl, *att_dot, *att_lbl, *q_dot, *q_lbl, *moon;
    pa_batt_t batt;
    uint8_t shift_i;
    int32_t breathe_last;
} pa_ambient_t;

enum { PA_PROV_SHEET_NONE = 0, PA_PROV_SHEET_ASK, PA_PROV_SHEET_STARTING };

/* BLE Wi-Fi setup: provisioning screen, long-press detector and confirm sheet (pa_ui_prov.c). */
typedef struct {
    lv_obj_t *root, *title, *qr_box, *qr, *noqr, *pin_cap, *pin, *name, *howto, *left;
    lv_obj_t *hit, *hdr_hit, *lp_ring, *sheet, *sh_cancel;
    pa_resp_ui_t sheet_resp;
    char payload[192];
    uint32_t t0, lp_t0, sheet_t0;
    lv_point_t lp_p0;
    bool shown, lp_active;
    uint8_t sheet_state;
} pa_prov_t;

/* Push-to-talk voice (pa_ui_voice.c). */
enum { PA_V_IDLE = 0, PA_V_REC, PA_V_THINK, PA_V_CARD, PA_V_SENDING, PA_V_DONE, PA_V_ERR, PA_V_REPLY_WAIT, PA_V_REPLY };

typedef struct {
    lv_obj_t *mic[2];  /* Home, task detail */
    lv_obj_t *root;    /* full-screen layer: recording view or card */
    lv_obj_t *rec, *halo, *vu, *disc, *icon, *x_icon, *timer, *ctx, *hint;
    lv_obj_t *card, *chip, *chip_lbl, *target, *quote, *quote_lbl, *reply, *projs, *proj[PA_VOICE_PROJECTS], *close;
    pa_resp_ui_t resp; /* hold-to-confirm for voice.confirm */
    uint8_t state;
    pa_vintent_t intent;
    bool cancel_zone, audio_on, ptt_hw, hands_free, heard;
    uint8_t noise;
    uint32_t loud_since, last_loud;
    int8_t proj_sel;
    uint8_t level;
    int32_t secs;
    char id[PA_ID_SZ], task[PA_ID_SZ], ctx_title[PA_TITLE_SZ];
    uint32_t seq, t0, rec_t0, seen, audio_seen, audio_t0;
    lv_point_t p0;
} pa_voice_t;

/* Moon glyph (quiet hours): a disc with an offset black disc cut out. */
typedef struct {
    lv_obj_t *root, *cut;
} pa_moon_t;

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
    lv_obj_t *clock, *clock_row;
    pa_moon_t moon;
    pa_batt_t batt;
    /* rect profile: list-based home */
    lv_obj_t *rows[PA_HOME_ROWS], *row_dot[PA_HOME_ROWS], *row_title[PA_HOME_ROWS], *row_meta[PA_HOME_ROWS];
    lv_obj_t *bar_name[PA_HOME_BARS], *bar[PA_HOME_BARS], *bar_pct[PA_HOME_BARS];
    lv_obj_t *more;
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
    uint8_t row_task[PA_HOME_ROWS];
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
    lv_obj_t *root, *body, *ring, *ring_lbl, *hero, *col, *parent, *chip, *chip_lbl, *title, *meta, *elapsed,
        *elapsed_cap, *progress, *req_box, *req_lbl, *req_det, *ro_hint, *kids_hdr, *kids_more, *hint;
    lv_obj_t *kid[PA_MAX_KIDS], *kid_dot[PA_MAX_KIDS], *kid_title[PA_MAX_KIDS], *kid_meta[PA_MAX_KIDS];
    char kid_id[PA_MAX_KIDS][PA_ID_SZ];
    lv_obj_t *comet[3]; /* head + tail dots circling the ring while running (small redraws) */
    pa_resp_ui_t resp;
    char task_id[PA_ID_SZ];
    char stack[PA_DETAIL_DEPTH][PA_ID_SZ];
    uint8_t depth;
    bool open;
    bool centred; /* body padding was set for the current task */
    bool title_one_line;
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
    lv_obj_t *root, *card, *ring, *wrap, *disc, *pulse, *icon, *kind, *title, *text, *det, *ro_hint, *hint;
    pa_resp_ui_t resp;
    bool shown;
    bool sticky;
    bool browsing;
    lv_obj_t *next;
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
    /* rect profile: header bar with clock, page title and status glyphs */
    lv_obj_t *hdr, *hdr_clock, *hdr_title, *hdr_status, *hdr_dot;
    pa_moon_t hdr_moon;
    pa_batt_t hdr_batt;
    pebble_power_t power; /* last get_power() reading */
    bool power_known, power_polled;
    uint32_t power_ms;
    pa_model_t model;
    pa_config_t cfg;
    pa_layout_t L;
    pa_home_t home;
    pa_tasks_t tasks;
    pa_detail_t detail;
    pa_quotas_t quotas;
    pa_overlay_t ov;
    pa_ambient_t amb;
    pa_prov_t prov;
    pa_voice_t voice;
    pa_moon_t amb_moon;
    pa_respond_t resp;
    lv_timer_t *anim_timer, *sec_timer;
    uint8_t page;
    pa_pwr_t pwr;
    bool screen_locked;
    bool quiet;           /* inside quiet hours right now */
    uint32_t resp_seen;   /* model->resp.count already handled */
    bool offset_saved;
    int16_t saved_offset;
    uint8_t shift_idx;
    uint32_t last_shift_ms, last_status_ms;
    uint32_t touch_log_ms; /* last touch `log` frame (rate limit) */
} pa_app_t;

extern pa_app_t g_pa;

/* Helpers (pa_ui.c) */
uint32_t pa_ms(void);
int64_t pa_now(void);
int64_t pa_snapshot_time(void);
lv_obj_t *pa_label(lv_obj_t *parent, const lv_font_t *font, uint32_t color);
void pa_label_set(lv_obj_t *lbl, const char *utf8); /* sanitises for the label's font */
void pa_label_oneline(lv_obj_t *lbl, int32_t w);     /* fixed width, one line, ellipsis */
void pa_fade_list(lv_obj_t *list);                  /* round: fade children near the top/bottom edge */
#define PA_SEP " \xE2\x80\xA2 "                    /* bullet separator (in the built-in fonts) */
lv_obj_t *pa_box(lv_obj_t *parent);                 /* plain, non-scrollable container */
lv_obj_t *pa_circle(lv_obj_t *parent, int32_t d, lv_color_t c);
void pa_send(const char *json, size_t len);
void pa_ui_wake(void);
void pa_ui_lock_screen(bool locked);
bool pa_ui_on_battery(void);
void pa_ui_apply_brightness(void);
void pa_ui_apply_settings(void);
void pa_app_persist(void);          /* pebble_app.c: kv_set changed settings / utc_offset */    /* brightness, quiet hours, volume after a settings change */
bool pa_ui_quiet_now(void);
/* Local wall clock "HH:MM" (24 h); false (and "") when the time or UTC offset is unknown. */
bool pa_clock_text(char *buf, size_t n);
void pa_moon_create(pa_moon_t *mo, lv_obj_t *parent, int32_t d, uint32_t color);
void pa_show(lv_obj_t *o, bool on);
void pa_text_color(lv_obj_t *o, lv_color_t c, lv_style_selector_t part); /* no-op if unchanged */
void pa_bg_color(lv_obj_t *o, lv_color_t c, lv_style_selector_t part);
void pa_haptic(uint16_t ms);        /* no-op in quiet hours or without haptics */
void pa_ui_create(void);
void pa_ui_sync(void); /* apply model changes to the screens */
void pa_ui_show_page(uint8_t page, bool anim);
void pa_ui_refresh_chrome(void);   /* status pill + rect header */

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
void pa_detail_back(void);          /* pop to the parent task, or close */
void pa_detail_push(const char *task_id);
void pa_detail_refresh(void);
void pa_detail_anim(uint32_t ms);

void pa_quotas_create(lv_obj_t *tile);
void pa_quotas_refresh(void);

void pa_overlay_create(void);
void pa_overlay_refresh(void);      /* show the head of the notification queue */
void pa_overlay_dismiss(bool user);
void pa_overlay_anim(uint32_t ms);
void pa_overlay_conn(void);         /* OTA progress overlay */
void pa_overlay_tasks_changed(void);

/* Ambient face (pa_ui_ambient.c) */
void pa_ambient_create(void);
void pa_ambient_enter(void);
void pa_ambient_leave(void);
void pa_ambient_tick(void);         /* 1 Hz: clock, glyphs, pixel shift */
void pa_ambient_anim(uint32_t ms);  /* attention breathing only */

/* Battery (pa_ui_batt.c) */
void pa_batt_create(pa_batt_t *b, lv_obj_t *parent, pa_batt_size_t size);
bool pa_batt_bind(pa_batt_t *b, const pebble_power_t *p, bool known);
void pa_power_poll(bool force);     /* get_power every PEBBLE_CFG_POWER_POLL_S; redraws only on change */
void pa_home_battery(const pebble_power_t *p, bool known);
void pa_ambient_battery(const pebble_power_t *p, bool known);

/* Wi-Fi setup (pa_ui_prov.c) */
void pa_prov_create(void);
void pa_prov_attach_home(lv_obj_t *tile);
void pa_prov_attach_header(lv_obj_t *hdr);
void pa_prov_refresh(void);         /* connection / page changed */
void pa_prov_tick(void);            /* 1 Hz: countdown, sheet timeouts */
bool pa_prov_keeps_awake(void);
bool pa_prov_covers(void);          /* the QR screen or the sheet hides Home */

/* Voice (pa_ui_voice.c) */
void pa_voice_create(void);
void pa_voice_attach_home(lv_obj_t *tile);
bool pa_voice_can_answer(const pa_task_t *t);
void pa_voice_attach_detail(lv_obj_t *root);
void pa_voice_refresh(void);        /* model / connection / screen changed */
void pa_voice_tick(void);           /* 1 Hz: timeouts */
void pa_voice_anim(uint32_t ms);    /* recording: VU ring and timer */
bool pa_voice_keeps_awake(void);
void pa_voice_cancel(void);
bool pa_voice_covers(void);
bool pa_voice_ptt(bool pressed);    /* pebble_app_on_ptt */

/* Respond (pa_ui_respond.c) */
void pa_resp_ui_create(pa_resp_ui_t *r, lv_obj_t *parent, int32_t w, bool compact);
/* Bind to a task (NULL hides). Returns true if anything is shown. */
bool pa_resp_ui_bind(pa_resp_ui_t *r, const pa_task_t *t);
/* Local-action mode (on_fire set): show these buttons / a status line instead. */
void pa_resp_ui_custom(pa_resp_ui_t *r, uint8_t n, const char *const *labels, const char *const *icons,
                       const uint32_t *colors);
void pa_resp_ui_message(pa_resp_ui_t *r, bool spin, bool ok, const char *text);
void pa_respond_result(void);      /* model->resp changed */
void pa_respond_tick(void);        /* timeouts, clearing the success state */
bool pa_respond_active_for(const char *req); /* pending/ok/error state shown for this request */

#ifdef __cplusplus
}
#endif
