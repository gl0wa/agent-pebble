/* SPDX-License-Identifier: MIT */
#include "pa_model.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pa_config.h"
#include "pa_util.h"

void pa_model_init(pa_model_t *m)
{
    memset(m, 0, sizeof(*m));
    pa_settings_defaults(&m->settings);
    m->conn = PA_CONN_SEARCHING;
    m->changed = PA_CH_TASKS | PA_CH_QUOTAS | PA_CH_ENVS | PA_CH_CONN | PA_CH_NOTIFY;
}

int64_t pa_model_now(const pa_model_t *m, uint32_t uptime_ms, int64_t fallback_epoch)
{
    if (m->synced) {
        /* Signed delta: correct across uptime wrap-around and for reads slightly before a sync. */
        int32_t d = (int32_t)(uptime_ms - m->sync_ms);
        return m->sync_epoch + (d >= 0 ? d / 1000 : -((999 - d) / 1000));
    }
    return fallback_epoch;
}

void pa_model_sync_clock(pa_model_t *m, int64_t epoch, uint32_t uptime_ms)
{
    if (epoch <= 0) {
        return;
    }
    m->synced = true;
    m->sync_epoch = epoch;
    m->sync_ms = uptime_ms;
    m->changed |= PA_CH_CLOCK;
}

void pa_model_set_utc_offset(pa_model_t *m, int minutes)
{
    if (minutes < -840 || minutes > 840) {
        return;
    }
    if (!m->have_offset || m->utc_offset_min != minutes) {
        m->have_offset = true;
        m->utc_offset_min = (int16_t)minutes;
        m->changed |= PA_CH_CLOCK;
    }
}

/* ---- settings ------------------------------------------------------------------------------ */

void pa_settings_defaults(pa_settings_t *s)
{
    s->sound = true;
    s->volume = PEBBLE_CFG_VOLUME;
    s->quiet_start = s->quiet_end = 0;
    s->brightness = PEBBLE_CFG_BRIGHTNESS;
    s->dim_s = PEBBLE_CFG_DIM_AFTER_S;
    s->off_s = PEBBLE_CFG_OFF_AFTER_S;
    s->ambient = PEBBLE_CFG_AMBIENT;
    s->pickup_wake = true;
}

typedef struct {
    const char *key;
    long lo, hi;
} pa_set_desc_t;

static const pa_set_desc_t k_set[PA_SET_COUNT] = {
    {"sound", 0, 1},          {"volume", 0, 100}, {"quiet_start", 0, 1439}, {"quiet_end", 0, 1439},
    {"brightness", 1, 100},   {"dim_s", 0, 65535}, {"off_s", 0, 65535},     {"ambient", 0, 1},
    {"pickup_wake", 0, 1},
};

const char *pa_settings_key(int bit)
{
    return (bit >= 0 && bit < PA_SET_COUNT) ? k_set[bit].key : NULL;
}

static long set_get(const pa_settings_t *s, int bit)
{
    switch (bit) {
    case 0: return s->sound;
    case 1: return s->volume;
    case 2: return s->quiet_start;
    case 3: return s->quiet_end;
    case 4: return s->brightness;
    case 5: return s->dim_s;
    case 6: return s->off_s;
    case 7: return s->ambient;
    case 8: return s->pickup_wake;
    default: return 0;
    }
}

static void set_put(pa_settings_t *s, int bit, long v)
{
    switch (bit) {
    case 0: s->sound = v != 0; break;
    case 1: s->volume = (uint8_t)v; break;
    case 2: s->quiet_start = (uint16_t)v; break;
    case 3: s->quiet_end = (uint16_t)v; break;
    case 4: s->brightness = (uint8_t)v; break;
    case 5: s->dim_s = (uint16_t)v; break;
    case 6: s->off_s = (uint16_t)v; break;
    case 7: s->ambient = v != 0; break;
    case 8: s->pickup_wake = v != 0; break;
    default: break;
    }
}

void pa_settings_get_str(const pa_settings_t *s, int bit, char *out, size_t n)
{
    if (n) {
        snprintf(out, n, "%ld", set_get(s, bit));
    }
}

bool pa_settings_set_str(pa_settings_t *s, int bit, const char *v)
{
    if (bit < 0 || bit >= PA_SET_COUNT || !v || !*v) {
        return false;
    }
    char *end = NULL;
    long x = strtol(v, &end, 10);
    if (end == v || *end || x < k_set[bit].lo || x > k_set[bit].hi) {
        return false;
    }
    set_put(s, bit, x);
    return true;
}

bool pa_settings_apply(pa_settings_t *s, int bit, long v)
{
    if (bit < 0 || bit >= PA_SET_COUNT) {
        return false;
    }
    if (v < k_set[bit].lo) {
        v = k_set[bit].lo;
    } else if (v > k_set[bit].hi) {
        v = k_set[bit].hi;
    }
    bool changed = set_get(s, bit) != v;
    set_put(s, bit, v);
    return changed;
}

bool pa_quiet_contains(uint16_t start, uint16_t end, int minute)
{
    if (start == end || minute < 0) {
        return false;
    }
    if (start < end) {
        return minute >= start && minute < end;
    }
    return minute >= start || minute < end; /* wraps past midnight */
}

int pa_local_minute(int64_t epoch, int utc_offset_min)
{
    if (epoch <= 0) {
        return -1;
    }
    int64_t t = epoch + (int64_t)utc_offset_min * 60;
    int64_t d = t % 86400;
    if (d < 0) {
        d += 86400;
    }
    return (int)(d / 60);
}

bool pa_phase_is_attention(pa_phase_t p)
{
    return p == PA_PHASE_WAITING_APPROVAL || p == PA_PHASE_WAITING_INPUT;
}

bool pa_phase_is_active(pa_phase_t p)
{
    return p == PA_PHASE_QUEUED || p == PA_PHASE_STARTING || p == PA_PHASE_RUNNING;
}

bool pa_phase_is_settled(pa_phase_t p)
{
    return p == PA_PHASE_COMPLETED || p == PA_PHASE_FAILED || p == PA_PHASE_INTERRUPTED || p == PA_PHASE_IDLE;
}

bool pa_task_needs_user(const pa_task_t *t)
{
    return pa_phase_is_attention(t->phase) || (t->req_kind != PA_REQ_NONE && t->req_blocking);
}

int pa_model_task_index(const pa_model_t *m, const char *id)
{
    if (!id || !id[0]) {
        return -1;
    }
    for (int i = 0; i < m->n_tasks; i++) {
        if (strcmp(m->tasks[i].id, id) == 0) {
            return i;
        }
    }
    return -1;
}

pa_task_t *pa_model_find_task(pa_model_t *m, const char *id)
{
    int i = pa_model_task_index(m, id);
    return i < 0 ? NULL : &m->tasks[i];
}

static void count_transition(pa_model_t *m, const pa_task_t *old, const pa_task_t *nw)
{
    pa_phase_t o = old ? old->phase : PA_PHASE_IDLE;
    bool was_att = old ? pa_task_needs_user(old) : false;
    if (old && o == nw->phase && was_att == pa_task_needs_user(nw)) {
        return;
    }
    if (nw->phase == PA_PHASE_COMPLETED && o != PA_PHASE_COMPLETED) {
        m->tr.completed++;
    } else if (nw->phase == PA_PHASE_FAILED && o != PA_PHASE_FAILED) {
        m->tr.failed++;
    } else if (pa_task_needs_user(nw) && !was_att) {
        m->tr.attention++;
    } else if (pa_phase_is_active(nw->phase) && !pa_phase_is_active(o)) {
        m->tr.started++;
    }
}

/* Slot to reuse when the table is full: the settled task that ended longest ago. */
static int eviction_slot(const pa_model_t *m)
{
    int best = -1;
    int64_t best_end = INT64_MAX;
    for (int i = 0; i < m->n_tasks; i++) {
        const pa_task_t *t = &m->tasks[i];
        if (pa_phase_is_settled(t->phase) && !pa_task_needs_user(t)) {
            int64_t e = t->ended ? t->ended : t->started;
            if (best < 0 || e < best_end) {
                best = i;
                best_end = e;
            }
        }
    }
    return best;
}

pa_task_t *pa_model_upsert_task(pa_model_t *m, const pa_task_t *t, bool track)
{
    if (!t->id[0]) {
        return NULL;
    }
    int i = pa_model_task_index(m, t->id);
    if (i >= 0) {
        if (track) {
            count_transition(m, &m->tasks[i], t);
        }
    } else {
        if (track) {
            count_transition(m, NULL, t);
        }
        if (m->n_tasks < PA_MAX_TASKS) {
            i = m->n_tasks++;
        } else {
            i = eviction_slot(m);
            if (i < 0) {
                i = PA_MAX_TASKS - 1; /* everything is active: drop the lowest-priority (last) one */
            }
        }
    }
    m->tasks[i] = *t;
    m->changed |= PA_CH_TASKS;
    return &m->tasks[i];
}

bool pa_model_delete_task(pa_model_t *m, const char *id)
{
    int i = pa_model_task_index(m, id);
    if (i < 0) {
        return false;
    }
    memmove(&m->tasks[i], &m->tasks[i + 1], (size_t)(m->n_tasks - i - 1) * sizeof(pa_task_t));
    m->n_tasks--;
    m->changed |= PA_CH_TASKS;
    return true;
}

void pa_model_replace_tasks(pa_model_t *m, const pa_task_t *tasks, uint8_t n)
{
    if (n > PA_MAX_TASKS) {
        n = PA_MAX_TASKS;
    }
    /* Count transitions only for tasks we already knew: a fresh snapshot after (re)connect
     * must not replay ripples for everything that completed while we were away. */
    if (m->have_state) {
        for (uint8_t k = 0; k < n; k++) {
            int i = pa_model_task_index(m, tasks[k].id);
            if (i >= 0) {
                count_transition(m, &m->tasks[i], &tasks[k]);
            } else if (pa_task_needs_user(&tasks[k])) {
                m->tr.attention++;
            }
        }
    }
    memcpy(m->tasks, tasks, (size_t)n * sizeof(pa_task_t));
    m->n_tasks = n;
    m->changed |= PA_CH_TASKS;
}

void pa_model_upsert_quota(pa_model_t *m, const pa_quota_t *q)
{
    if (!q->provider[0]) {
        return;
    }
    int slot = -1;
    for (int i = 0; i < m->n_quotas; i++) {
        if (strcmp(m->quotas[i].provider, q->provider) == 0) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        if (m->n_quotas >= PA_MAX_QUOTAS) {
            return;
        }
        slot = m->n_quotas++;
    }
    m->quotas[slot] = *q;
    m->changed |= PA_CH_QUOTAS;
}

void pa_model_set_envs(pa_model_t *m, const pa_env_t *envs, uint8_t n)
{
    if (n > PA_MAX_ENVS) {
        n = PA_MAX_ENVS;
    }
    memcpy(m->envs, envs, (size_t)n * sizeof(pa_env_t));
    m->n_envs = n;
    m->changed |= PA_CH_ENVS;
}

bool pa_model_push_notify(pa_model_t *m, const pa_notify_t *n)
{
    if (n->id[0]) {
        for (int i = 0; i < PA_SEEN_IDS; i++) {
            if (strcmp(m->seen[i], n->id) == 0) {
                return false;
            }
        }
        pa_strlcpy_utf8(m->seen[m->seen_pos], n->id, PA_ID_SZ);
        m->seen_pos = (uint8_t)((m->seen_pos + 1) % PA_SEEN_IDS);
    }
    if (m->nq_len == PA_NOTIFY_Q) {
        /* Full: drop the oldest non-sticky one behind the head, else the oldest behind the head. */
        int drop = 1;
        for (int i = 1; i < PA_NOTIFY_Q; i++) {
            if (m->nq[i].level == PA_LEVEL_INFO) {
                drop = i;
                break;
            }
        }
        memmove(&m->nq[drop], &m->nq[drop + 1], (size_t)(PA_NOTIFY_Q - drop - 1) * sizeof(pa_notify_t));
        m->nq_len--;
    }
    /* Errors and attention jump ahead of queued info items (but never replace the head). */
    int pos = m->nq_len;
    if (n->level != PA_LEVEL_INFO) {
        while (pos > 1 && m->nq[pos - 1].level == PA_LEVEL_INFO) {
            pos--;
        }
    }
    memmove(&m->nq[pos + 1], &m->nq[pos], (size_t)(m->nq_len - pos) * sizeof(pa_notify_t));
    m->nq[pos] = *n;
    if (n->kind == PA_NK_NEEDS_INPUT || n->kind == PA_NK_NEEDS_APPROVAL || n->kind == PA_NK_INFO) {
        const pa_task_t *task = pa_model_find_task(m, n->task);
        if (task && pa_task_needs_user(task)) {
            pa_strlcpy_utf8(m->nq[pos].request, task->req_id, PA_ID_SZ);
        }
    }
    m->nq_len++;
    m->changed |= PA_CH_NOTIFY;
    return true;
}

bool pa_model_pop_notify(pa_model_t *m, pa_notify_t *out)
{
    if (m->nq_len == 0) {
        return false;
    }
    if (out) {
        *out = m->nq[0];
    }
    memmove(&m->nq[0], &m->nq[1], (size_t)(m->nq_len - 1) * sizeof(pa_notify_t));
    m->nq_len--;
    m->changed |= PA_CH_NOTIFY;
    return true;
}

void pa_model_set_conn(pa_model_t *m, pa_conn_t c, const char *detail)
{
    if (c != PA_CONN_CONNECTED) {
        /* Setup and OTA can temporarily cover a still-connected bridge. */
        if (c != PA_CONN_PROVISIONING && c != PA_CONN_UPDATING) {
            m->have_state = false;
            m->voice.enabled = false;
        }
        m->nq_len = 0;
        m->changed |= PA_CH_NOTIFY;
    }
    m->conn = c;
    pa_strlcpy_utf8(m->conn_detail, detail, sizeof(m->conn_detail));
    m->changed |= PA_CH_CONN;
}

uint32_t pa_model_take_changes(pa_model_t *m, pa_transitions_t *tr)
{
    uint32_t c = m->changed;
    if (tr) {
        *tr = m->tr;
    }
    memset(&m->tr, 0, sizeof(m->tr));
    m->changed = 0;
    return c;
}

void pa_model_summarize(const pa_model_t *m, int64_t now, int64_t recent_s, pa_summary_t *s)
{
    memset(s, 0, sizeof(*s));
    s->first_attention = s->first_running = s->first_limited = s->first_failed = s->last_completed = -1;
    int64_t last_end = -1;
    for (int i = 0; i < m->n_tasks; i++) {
        const pa_task_t *t = &m->tasks[i];
        bool child = t->parent[0] && pa_model_task_index(m, t->parent) >= 0;
        if (pa_task_needs_user(t)) {
            s->attention++;
            if (s->first_attention < 0) {
                s->first_attention = i;
            }
        } else if (pa_phase_is_active(t->phase)) {
            s->running_all++;
            if (child) {
                s->subagents++;
            } else {
                s->running++;
                if (s->first_running < 0) {
                    s->first_running = i;
                }
            }
        } else if (t->phase == PA_PHASE_LIMITED) {
            s->limited++;
            if (s->first_limited < 0) {
                s->first_limited = i;
            }
        } else if (t->phase == PA_PHASE_FAILED || t->phase == PA_PHASE_COMPLETED) {
            bool recent = !t->ended || now <= 0 || now - t->ended <= recent_s;
            if (recent && t->phase == PA_PHASE_FAILED) {
                s->failed++;
                if (s->first_failed < 0) {
                    s->first_failed = i;
                }
            }
            if (t->phase == PA_PHASE_COMPLETED) {
                if (recent) {
                    s->completed++;
                }
                if (t->ended > last_end) {
                    last_end = t->ended;
                    s->last_completed = i;
                }
            }
        }
        /* Reported child counts on running parents whose children are not in the list. */
        if (pa_phase_is_active(t->phase) && !child && t->children > 0) {
            int listed = 0;
            for (int k = 0; k < m->n_tasks; k++) {
                if (strcmp(m->tasks[k].parent, t->id) == 0 && pa_phase_is_active(m->tasks[k].phase)) {
                    listed++;
                }
            }
            if (t->children > listed) {
                int extra = t->children - listed;
                s->subagents = (uint8_t)(s->subagents + (extra > 50 ? 50 : extra));
            }
        }
    }
}
