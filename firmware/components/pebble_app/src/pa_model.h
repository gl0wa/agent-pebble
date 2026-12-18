/*
 * AgentPebble state model: tasks, quotas, environments, connection, clock and pending
 * notifications, in fixed-size storage (no allocation). Pure C, no LVGL calls.
 *
 * Writers (protocol decoder, connection callbacks) set bits in `changed` and bump counters
 * for one-shot transitions; the UI consumes them with pa_model_take_changes().
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Large static state (the model, decode scratch) lives in PSRAM on the device when the build allows
 * it: internal RAM is the scarce resource there. sdkconfig.h is plain macros, not a platform API. */
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#if defined(CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY) && CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY
#define PA_EXT_BSS __attribute__((section(".ext_ram.bss")))
#else
#define PA_EXT_BSS
#endif

#define PA_MAX_TASKS   24
#define PA_MAX_QUOTAS  8
#define PA_MAX_WINDOWS 4
#define PA_MAX_ENVS    8
#define PA_NOTIFY_Q    6   /* pending (not yet dismissed) notifications */
#define PA_SEEN_IDS    16  /* recently seen notification ids, for de-duplication */

/* String buffer sizes: protocol max UTF-8 bytes + NUL. */
#define PA_ID_SZ       25
#define PA_ENV_SZ      17
#define PA_PROJECT_SZ  33
#define PA_TITLE_SZ    65
#define PA_PROVIDER_SZ 17
#define PA_MODEL_SZ    25
#define PA_LABEL_SZ    25
#define PA_SUMMARY_SZ  97
#define PA_RDETAIL_SZ  281 /* request.detail (transport v2) */
#define PA_OFFER_SZ    33  /* request.offer / voice offer: 32 lowercase hex */
#define PA_NTEXT_SZ    129
#define PA_DETAIL_SZ   48
#define PA_MAX_OPTIONS 4   /* request.options (v1.1) */
#define PA_OPT_ID_SZ   25
#define PA_OPT_LABEL_SZ 17
#define PA_ERR_SZ      49
#define PA_VTEXT_SZ    281 /* voice.transcript / voice.reply text (v1.2) */
#define PA_VOICE_ACTIONS  4
#define PA_VOICE_PROJECTS 6

typedef enum {
    PA_PHASE_IDLE = 0, /* also the neutral value for unknown phases */
    PA_PHASE_QUEUED,
    PA_PHASE_STARTING,
    PA_PHASE_RUNNING,
    PA_PHASE_WAITING_APPROVAL,
    PA_PHASE_WAITING_INPUT,
    PA_PHASE_LIMITED,
    PA_PHASE_COMPLETED,
    PA_PHASE_FAILED,
    PA_PHASE_INTERRUPTED,
    PA_PHASE_COUNT
} pa_phase_t;

typedef enum { PA_REQ_NONE = 0, PA_REQ_APPROVAL, PA_REQ_QUESTION, PA_REQ_AUTH, PA_REQ_OTHER } pa_req_kind_t;

typedef struct {
    char id[PA_OPT_ID_SZ];
    char label[PA_OPT_LABEL_SZ];
} pa_option_t;

typedef struct {
    char id[PA_ID_SZ];
    char env[PA_ENV_SZ];
    char project[PA_PROJECT_SZ];
    char title[PA_TITLE_SZ];
    char parent[PA_ID_SZ];
    char provider[PA_PROVIDER_SZ];
    char model[PA_MODEL_SZ];
    pa_phase_t phase;
    int64_t started;     /* epoch s, 0 = unknown */
    int64_t ended;       /* epoch s, 0 = unknown */
    int64_t limit_reset; /* epoch s, 0 = unknown */
    int16_t prog_done;   /* -1 = unknown */
    int16_t prog_total;  /* -1 = unknown */
    char prog_label[PA_LABEL_SZ];
    pa_req_kind_t req_kind; /* PA_REQ_NONE = no request */
    bool req_blocking;
    char req_id[PA_ID_SZ];
    char req_summary[PA_SUMMARY_SZ];
    char req_detail[PA_RDETAIL_SZ]; /* v2: redacted context, may be empty */
    char req_offer[PA_OFFER_SZ];    /* v2: single-use offer, echoed in `respond` */
    uint8_t n_options; /* > 0 only when the device may `respond`: options plus a valid offer */
    pa_option_t options[PA_MAX_OPTIONS];
    int16_t children; /* -1 = unknown */
} pa_task_t;

typedef enum { PA_QSTAT_OK = 0, PA_QSTAT_STALE, PA_QSTAT_UNAVAILABLE } pa_qstat_t;
typedef enum { PA_WIN_SESSION = 0, PA_WIN_WEEKLY, PA_WIN_MONTHLY, PA_WIN_OTHER } pa_win_kind_t;

typedef struct {
    pa_win_kind_t kind;
    char label[13];
    int8_t used;    /* 0..100, -1 = unknown */
    int64_t resets; /* epoch s, 0 = unknown */
} pa_window_t;

typedef struct {
    char provider[PA_PROVIDER_SZ];
    char label[PA_PROVIDER_SZ];
    pa_qstat_t status;
    int64_t checked;
    uint8_t n_windows;
    pa_window_t w[PA_MAX_WINDOWS];
} pa_quota_t;

typedef struct {
    char id[PA_ENV_SZ];
    char name[PA_PROJECT_SZ];
    char kind[PA_ENV_SZ];
    bool online;
} pa_env_t;

typedef enum { PA_LEVEL_INFO = 0, PA_LEVEL_ATTENTION, PA_LEVEL_ERROR } pa_level_t;
typedef enum {
    PA_NK_INFO = 0, /* neutral value for unknown kinds */
    PA_NK_COMPLETED,
    PA_NK_FAILED,
    PA_NK_NEEDS_APPROVAL,
    PA_NK_NEEDS_INPUT,
    PA_NK_LIMITED,
} pa_nkind_t;

typedef struct {
    char id[PA_ID_SZ];
    char task[PA_ID_SZ];
    char request[PA_ID_SZ]; /* local binding to a request seen at enqueue time */
    pa_level_t level;
    pa_nkind_t kind;
    char title[PA_TITLE_SZ];
    char text[PA_NTEXT_SZ];
    int64_t at;
} pa_notify_t;

/* Connection state mirrors pebble_conn_state_t (pebble_app.h); kept as int to stay LVGL-free. */
typedef enum {
    PA_CONN_NO_WIFI = 0,
    PA_CONN_SEARCHING,
    PA_CONN_CONNECTING,
    PA_CONN_CONNECTED,
    PA_CONN_AUTH_FAILED,
    PA_CONN_UPDATING,
    PA_CONN_PROVISIONING, /* BLE Wi-Fi setup; detail = "<adv name> <PIN>" */
    PA_CONN_COUNT
} pa_conn_t;

/* Bits of pa_model_t.changed. */
enum {
    PA_CH_TASKS = 1u << 0,
    PA_CH_QUOTAS = 1u << 1,
    PA_CH_ENVS = 1u << 2,
    PA_CH_CONN = 1u << 3,
    PA_CH_NOTIFY = 1u << 4,
    PA_CH_CLOCK = 1u << 5,
    PA_CH_OTA = 1u << 6,
    PA_CH_SETTINGS = 1u << 7,
    PA_CH_RESPOND = 1u << 8,
    PA_CH_VOICE = 1u << 9, /* voice capability, voice.* or audio.* frame */
};

/* v1.1 `settings` (docs/protocol.md). Persisted by the app through hal->kv_set. */
typedef struct {
    bool sound;
    uint8_t volume;       /* 0..100 */
    uint16_t quiet_start; /* minutes after local midnight, 0..1439 */
    uint16_t quiet_end;   /* == quiet_start: no quiet hours */
    uint8_t brightness;   /* 1..100 */
    uint16_t dim_s;       /* 0 = never */
    uint16_t off_s;       /* 0 = never */
    bool ambient;
    bool pickup_wake;
} pa_settings_t;

/* Bits of pa_model_t.settings_dirty: keys received but not yet applied/persisted. */
enum {
    PA_SET_SOUND = 1u << 0,
    PA_SET_VOLUME = 1u << 1,
    PA_SET_QUIET_START = 1u << 2,
    PA_SET_QUIET_END = 1u << 3,
    PA_SET_BRIGHTNESS = 1u << 4,
    PA_SET_DIM_S = 1u << 5,
    PA_SET_OFF_S = 1u << 6,
    PA_SET_AMBIENT = 1u << 7,
    PA_SET_PICKUP_WAKE = 1u << 8,
    PA_SET_COUNT = 9,
};

void pa_settings_defaults(pa_settings_t *s);
/* kv key name of a PA_SET_* bit index (0..PA_SET_COUNT-1). */
const char *pa_settings_key(int bit);
/* Decimal string value of a setting (bools as 0/1) / parse one (false if invalid or out of range). */
void pa_settings_get_str(const pa_settings_t *s, int bit, char *out, size_t n);
bool pa_settings_set_str(pa_settings_t *s, int bit, const char *v);
/* Set one value, clamped to its range. Returns true if it changed. */
bool pa_settings_apply(pa_settings_t *s, int bit, long v);
/* Local minute of day is inside [start, end), wrapping past midnight; start == end means never. */
bool pa_quiet_contains(uint16_t start, uint16_t end, int minute_of_day);
/* Local minute of day (0..1439) for `epoch` at `utc_offset_min`; -1 if epoch <= 0. */
int pa_local_minute(int64_t epoch, int utc_offset_min);

/* Last `respond.result` from the bridge. */
typedef struct {
    char request[PA_ID_SZ];
    bool ok;
    char error[PA_ERR_SZ];
    uint32_t count; /* bumps on every result */
} pa_respond_result_t;

/* v1.2 voice (docs/protocol.md "Voice"). */
typedef enum { PA_VI_NONE = 0, PA_VI_REPLY, PA_VI_ANSWER, PA_VI_STATUS, PA_VI_NEW } pa_vintent_t;
#define PA_VI_BIT(i) (1u << (i))

typedef enum { PA_VF_NONE = 0, PA_VF_TRANSCRIPT, PA_VF_REPLY, PA_VF_RESULT } pa_vframe_t;

typedef struct {
    char id[PA_ID_SZ];
    char name[PA_PROJECT_SZ];
} pa_vproject_t;

typedef struct {
    /* hello.voice: present = the bridge accepts voice sessions */
    bool enabled;
    bool stt, tts;
    uint8_t actions; /* PA_VI_BIT(intent) for each advertised action */

    /* Last voice.* frame. `text` is shared: the transcript, then a reply or a result. */
    pa_vframe_t last;
    char id[PA_ID_SZ];
    char text[PA_VTEXT_SZ];
    char mode[12]; /* PoC conversation mode (brief, debrief, checkin, catchup, plan, chat); "" = classic voice */
    pa_vintent_t intent;
    char target_task[PA_ID_SZ];
    char target_title[PA_TITLE_SZ];
    uint8_t n_actions;
    pa_option_t actions_v[PA_VOICE_ACTIONS];
    uint8_t n_projects;
    pa_vproject_t projects[PA_VOICE_PROJECTS];
    char offer[PA_OFFER_SZ]; /* optional; echoed in voice.confirm when present */
    bool ok;
    char error[PA_ERR_SZ];
    uint32_t count; /* bumps on every voice.* frame */

    /* audio.start / audio.end */
    bool audio_on;
    uint32_t audio_rate;
    uint32_t audio_count; /* bumps on every audio.start / audio.end */
} pa_voice_rx_t;

/* One-shot task transitions observed by upserts (not by the initial snapshot). */
typedef struct {
    uint16_t completed;
    uint16_t failed;
    uint16_t attention;
    uint16_t started;
} pa_transitions_t;

typedef struct {
    pa_task_t tasks[PA_MAX_TASKS];
    uint8_t n_tasks;
    pa_quota_t quotas[PA_MAX_QUOTAS];
    uint8_t n_quotas;
    pa_env_t envs[PA_MAX_ENVS];
    uint8_t n_envs;

    pa_notify_t nq[PA_NOTIFY_Q]; /* FIFO, nq[0] is shown */
    uint8_t nq_len;
    char seen[PA_SEEN_IDS][PA_ID_SZ];
    uint8_t seen_pos;

    pa_conn_t conn;
    char conn_detail[PA_DETAIL_SZ];
    uint8_t ota_pct;

    /* Clock: bridge time `sync_epoch` was observed at local uptime `sync_ms`. */
    bool synced;
    int64_t sync_epoch;
    uint32_t sync_ms;
    bool have_offset;       /* v1.1 utc_offset seen (or restored from kv) */
    int16_t utc_offset_min; /* host UTC offset, minutes, DST included */

    pa_settings_t settings;
    uint16_t settings_dirty; /* PA_SET_* bits */
    pa_respond_result_t resp;
    pa_voice_rx_t voice;

    bool have_snapshot; /* includes the cached snapshot from a previous connection */
    int64_t offline_since;
    bool have_state; /* a full `state` was received since connecting */
    uint32_t seq;
    uint8_t bridge_v;

    uint32_t changed;
    pa_transitions_t tr;
    uint32_t frames_ok;
    uint32_t frames_bad;
} pa_model_t;

static inline bool pa_model_live(const pa_model_t *m)
{
    return m->conn == PA_CONN_CONNECTED && m->have_state;
}

void pa_model_init(pa_model_t *m);

/* Epoch seconds now: bridge-synced clock if available, else `fallback_epoch` (0 = unknown). */
int64_t pa_model_now(const pa_model_t *m, uint32_t uptime_ms, int64_t fallback_epoch);
void pa_model_sync_clock(pa_model_t *m, int64_t epoch, uint32_t uptime_ms);
void pa_model_set_utc_offset(pa_model_t *m, int minutes);

pa_task_t *pa_model_find_task(pa_model_t *m, const char *id);
int pa_model_task_index(const pa_model_t *m, const char *id);
/* Insert or replace by id. Returns the stored task or NULL if `t->id` is empty.
 * `track` enables transition counting (false for full-state replaces of unknown tasks). */
pa_task_t *pa_model_upsert_task(pa_model_t *m, const pa_task_t *t, bool track);
bool pa_model_delete_task(pa_model_t *m, const char *id);
void pa_model_replace_tasks(pa_model_t *m, const pa_task_t *tasks, uint8_t n);

void pa_model_upsert_quota(pa_model_t *m, const pa_quota_t *q);
void pa_model_set_envs(pa_model_t *m, const pa_env_t *envs, uint8_t n);

/* Queue a notification unless its id was seen recently. Returns true if queued. */
bool pa_model_push_notify(pa_model_t *m, const pa_notify_t *n);
/* Remove the head notification (after it was dismissed); copies it to `out` if non-NULL. */
bool pa_model_pop_notify(pa_model_t *m, pa_notify_t *out);

void pa_model_set_conn(pa_model_t *m, pa_conn_t c, const char *detail);

/* Read-and-clear the change mask and transitions. */
uint32_t pa_model_take_changes(pa_model_t *m, pa_transitions_t *tr);

/* Helpers used by the UI. */
bool pa_phase_is_attention(pa_phase_t p);
bool pa_phase_is_active(pa_phase_t p);  /* queued / starting / running */
bool pa_phase_is_settled(pa_phase_t p); /* completed / failed / interrupted / idle */
bool pa_task_needs_user(const pa_task_t *t);

typedef struct {
    uint8_t attention;    /* tasks waiting for the user */
    uint8_t running;      /* top-level active tasks */
    uint8_t running_all;  /* active tasks including subagents */
    uint8_t subagents;    /* active child tasks + reported child counts */
    uint8_t limited;
    uint8_t failed;       /* failed within the "recent" window */
    uint8_t completed;    /* completed within the "recent" window */
    int first_attention;  /* task index or -1 */
    int first_running;
    int first_limited;
    int first_failed;
    int last_completed;
} pa_summary_t;

void pa_model_summarize(const pa_model_t *m, int64_t now, int64_t recent_s, pa_summary_t *s);

#ifdef __cplusplus
}
#endif
