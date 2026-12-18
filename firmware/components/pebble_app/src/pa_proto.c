/* SPDX-License-Identifier: MIT */
#include "pa_proto.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "pa_util.h"

/* cJSON recurses per nesting level (parse and delete). Bound it well below its own limit so a
 * hostile frame cannot exhaust the (small) LVGL task stack. Our frames nest at most 4 deep. */
#define PA_MAX_DEPTH 12

/* Scratch for full-state decodes; static to keep it off the stack (about 10 KB). */
PA_EXT_BSS static pa_task_t s_tasks[PA_MAX_TASKS];
PA_EXT_BSS static pa_env_t s_envs[PA_MAX_ENVS];

static bool depth_ok(const char *s, size_t len)
{
    int depth = 0;
    bool in_str = false;
    for (size_t i = 0; i < len; i++) {
        char c = s[i];
        if (in_str) {
            if (c == '\\') {
                i++;
            } else if (c == '"') {
                in_str = false;
            }
        } else if (c == '"') {
            in_str = true;
        } else if (c == '{' || c == '[') {
            if (++depth > PA_MAX_DEPTH) {
                return false;
            }
        } else if (c == '}' || c == ']') {
            depth--;
        }
    }
    return true;
}

static const char *jstr(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static int64_t jint(const cJSON *o, const char *key, int64_t def, int64_t lo, int64_t hi)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    if (!cJSON_IsNumber(v)) {
        return def;
    }
    double d = v->valuedouble;
    if (isnan(d)) {
        return def;
    }
    if (d < (double)lo) {
        return lo;
    }
    if (d > (double)hi) {
        return hi;
    }
    return (int64_t)d;
}

static bool jbool(const cJSON *o, const char *key, bool def)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    if (cJSON_IsBool(v)) {
        return cJSON_IsTrue(v);
    }
    return def;
}

#define EPOCH_MAX ((int64_t)1 << 40)
#define COPY(dst, obj, key) pa_strlcpy_utf8((dst), jstr((obj), (key)), sizeof(dst))

/* Transport v2 offers are exactly 32 lowercase hex characters; anything else is no offer. */
static void copy_offer(char dst[PA_OFFER_SZ], const cJSON *obj)
{
    const char *s = jstr(obj, "offer");
    dst[0] = 0;
    if (!s || strlen(s) != PA_OFFER_SZ - 1) {
        return;
    }
    for (const char *p = s; *p; p++) {
        if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'))) {
            return;
        }
    }
    memcpy(dst, s, PA_OFFER_SZ);
}

typedef struct {
    const char *name;
    int value;
} pa_enum_entry_t;

static int enum_lookup(const pa_enum_entry_t *tab, size_t n, const char *s, int def)
{
    if (!s) {
        return def;
    }
    for (size_t i = 0; i < n; i++) {
        if (strcmp(tab[i].name, s) == 0) {
            return tab[i].value;
        }
    }
    return def;
}

#define LOOKUP(tab, s, def) enum_lookup((tab), sizeof(tab) / sizeof((tab)[0]), (s), (def))

static const pa_enum_entry_t k_phases[] = {
    {"queued", PA_PHASE_QUEUED},
    {"starting", PA_PHASE_STARTING},
    {"running", PA_PHASE_RUNNING},
    {"waiting_approval", PA_PHASE_WAITING_APPROVAL},
    {"waiting_input", PA_PHASE_WAITING_INPUT},
    {"limited", PA_PHASE_LIMITED},
    {"completed", PA_PHASE_COMPLETED},
    {"failed", PA_PHASE_FAILED},
    {"interrupted", PA_PHASE_INTERRUPTED},
    {"idle", PA_PHASE_IDLE},
};

static const pa_enum_entry_t k_nkinds[] = {
    {"completed", PA_NK_COMPLETED},
    {"failed", PA_NK_FAILED},
    {"needs_approval", PA_NK_NEEDS_APPROVAL},
    {"needs_input", PA_NK_NEEDS_INPUT},
    {"limited", PA_NK_LIMITED},
    {"info", PA_NK_INFO},
};

static const pa_enum_entry_t k_levels[] = {
    {"info", PA_LEVEL_INFO},
    {"attention", PA_LEVEL_ATTENTION},
    {"error", PA_LEVEL_ERROR},
};

static const pa_enum_entry_t k_reqs[] = {
    {"approval", PA_REQ_APPROVAL},
    {"question", PA_REQ_QUESTION},
    {"auth", PA_REQ_AUTH},
};

static const pa_enum_entry_t k_qstat[] = {
    {"ok", PA_QSTAT_OK},
    {"stale", PA_QSTAT_STALE},
    {"unavailable", PA_QSTAT_UNAVAILABLE},
};

static const pa_enum_entry_t k_wins[] = {
    {"session", PA_WIN_SESSION},
    {"weekly", PA_WIN_WEEKLY},
    {"monthly", PA_WIN_MONTHLY},
    {"other", PA_WIN_OTHER},
};

pa_phase_t pa_proto_phase(const char *s) { return (pa_phase_t)LOOKUP(k_phases, s, PA_PHASE_IDLE); }
pa_nkind_t pa_proto_nkind(const char *s) { return (pa_nkind_t)LOOKUP(k_nkinds, s, PA_NK_INFO); }
pa_level_t pa_proto_level(const char *s) { return (pa_level_t)LOOKUP(k_levels, s, PA_LEVEL_INFO); }

static bool decode_task(const cJSON *o, pa_task_t *t)
{
    if (!cJSON_IsObject(o)) {
        return false;
    }
    memset(t, 0, sizeof(*t));
    COPY(t->id, o, "id");
    if (!t->id[0]) {
        return false;
    }
    COPY(t->env, o, "env");
    COPY(t->project, o, "project");
    COPY(t->title, o, "title");
    COPY(t->parent, o, "parent");
    COPY(t->provider, o, "provider");
    COPY(t->model, o, "model");
    t->phase = pa_proto_phase(jstr(o, "phase"));
    t->started = jint(o, "started", 0, 0, EPOCH_MAX);
    t->ended = jint(o, "ended", 0, 0, EPOCH_MAX);
    t->limit_reset = jint(o, "limit_reset", 0, 0, EPOCH_MAX);
    t->children = (int16_t)jint(o, "children", -1, 0, 999);
    t->prog_done = t->prog_total = -1;

    const cJSON *p = cJSON_GetObjectItemCaseSensitive(o, "progress");
    if (cJSON_IsObject(p)) {
        t->prog_done = (int16_t)jint(p, "done", -1, 0, 32767);
        t->prog_total = (int16_t)jint(p, "total", -1, 0, 32767);
        COPY(t->prog_label, p, "label");
    }
    const cJSON *r = cJSON_GetObjectItemCaseSensitive(o, "request");
    if (cJSON_IsObject(r)) {
        t->req_kind = (pa_req_kind_t)LOOKUP(k_reqs, jstr(r, "kind"), PA_REQ_OTHER);
        t->req_blocking = jbool(r, "blocking", t->req_kind == PA_REQ_APPROVAL || t->req_kind == PA_REQ_QUESTION);
        COPY(t->req_id, r, "id");
        COPY(t->req_summary, r, "summary");
        COPY(t->req_detail, r, "detail");
        copy_offer(t->req_offer, r);
        const cJSON *opts = cJSON_GetObjectItemCaseSensitive(r, "options");
        const cJSON *o2;
        const cJSON *oarr = cJSON_IsArray(opts) ? opts : NULL;
        cJSON_ArrayForEach(o2, oarr)
        {
            if (t->n_options >= PA_MAX_OPTIONS) {
                break;
            }
            pa_option_t *op = &t->options[t->n_options];
            if (!cJSON_IsObject(o2)) {
                continue;
            }
            const char *oid = jstr(o2, "id");
            if (!oid || !oid[0] || strlen(oid) >= sizeof(op->id)) {
                continue; /* no id, or one we would truncate: answering it would name another option */
            }
            COPY(op->id, o2, "id");
            COPY(op->label, o2, "label");
            if (!op->label[0]) {
                pa_strlcpy_utf8(op->label, op->id, sizeof(op->label));
            }
            t->n_options++;
        }
        const char *rid = jstr(r, "id");
        if (!t->req_id[0] || strlen(rid) >= sizeof(t->req_id) || strlen(t->id) != strlen(jstr(o, "id"))) {
            t->n_options = 0; /* a respond must name the request and task exactly (no truncated ids) */
        }
        if (!t->req_offer[0]) {
            t->n_options = 0; /* v2: no single-use offer, nothing to answer with: read-only */
        }
    }
    return true;
}

static bool decode_quota(const cJSON *o, pa_quota_t *q)
{
    if (!cJSON_IsObject(o)) {
        return false;
    }
    memset(q, 0, sizeof(*q));
    COPY(q->provider, o, "provider");
    if (!q->provider[0]) {
        return false;
    }
    COPY(q->label, o, "label");
    if (!q->label[0]) {
        pa_strlcpy_utf8(q->label, q->provider, sizeof(q->label));
    }
    /* Unknown status is shown as "stale": honest about not knowing. */
    q->status = (pa_qstat_t)LOOKUP(k_qstat, jstr(o, "status"), PA_QSTAT_STALE);
    q->checked = jint(o, "checked", 0, 0, EPOCH_MAX);
    const cJSON *ws = cJSON_GetObjectItemCaseSensitive(o, "windows");
    const cJSON *w;
    const cJSON *warr = cJSON_IsArray(ws) ? ws : NULL;
    cJSON_ArrayForEach(w, warr)
    {
        if (q->n_windows >= PA_MAX_WINDOWS) {
            break;
        }
        if (!cJSON_IsObject(w)) {
            continue;
        }
        pa_window_t *dst = &q->w[q->n_windows++];
        dst->kind = (pa_win_kind_t)LOOKUP(k_wins, jstr(w, "kind"), PA_WIN_OTHER);
        COPY(dst->label, w, "label");
        dst->used = (int8_t)jint(w, "used", -1, 0, 100);
        dst->resets = jint(w, "resets", 0, 0, EPOCH_MAX);
    }
    return true;
}

static uint8_t decode_envs(const cJSON *arr, pa_env_t *out)
{
    uint8_t n = 0;
    const cJSON *e;
    cJSON_ArrayForEach(e, arr)
    {
        if (n >= PA_MAX_ENVS) {
            break;
        }
        if (!cJSON_IsObject(e)) {
            continue;
        }
        pa_env_t *d = &out[n];
        memset(d, 0, sizeof(*d));
        COPY(d->id, e, "id");
        COPY(d->name, e, "name");
        COPY(d->kind, e, "kind");
        d->online = jbool(e, "online", true);
        if (!d->name[0]) {
            pa_strlcpy_utf8(d->name, d->id, sizeof(d->name));
        }
        n++;
    }
    return n;
}

static void apply_envs(pa_model_t *m, const cJSON *root)
{
    const cJSON *envs = cJSON_GetObjectItemCaseSensitive(root, "envs");
    if (cJSON_IsArray(envs)) {
        uint8_t n = decode_envs(envs, s_envs);
        pa_model_set_envs(m, s_envs, n);
    }
}

static void handle_state(pa_model_t *m, const cJSON *root)
{
    const cJSON *tasks = cJSON_GetObjectItemCaseSensitive(root, "tasks");
    if (cJSON_IsArray(tasks)) {
        uint8_t n = 0;
        const cJSON *t;
        cJSON_ArrayForEach(t, tasks)
        {
            if (n >= PA_MAX_TASKS) {
                break;
            }
            if (decode_task(t, &s_tasks[n])) {
                /* drop duplicate ids within one snapshot */
                bool dup = false;
                for (uint8_t k = 0; k < n; k++) {
                    if (strcmp(s_tasks[k].id, s_tasks[n].id) == 0) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) {
                    n++;
                }
            }
        }
        pa_model_replace_tasks(m, s_tasks, n);
    }
    const cJSON *quotas = cJSON_GetObjectItemCaseSensitive(root, "quotas");
    if (cJSON_IsArray(quotas)) {
        m->n_quotas = 0;
        m->changed |= PA_CH_QUOTAS;
        const cJSON *q;
        cJSON_ArrayForEach(q, quotas)
        {
            pa_quota_t tmp;
            if (decode_quota(q, &tmp)) {
                pa_model_upsert_quota(m, &tmp);
            }
        }
    }
    apply_envs(m, root);
    if (cJSON_IsArray(tasks)) {
        m->have_snapshot = true;
        m->have_state = true;
    }
}

static void handle_notify(pa_model_t *m, const cJSON *root)
{
    pa_notify_t n;
    memset(&n, 0, sizeof(n));
    COPY(n.id, root, "id");
    COPY(n.task, root, "task");
    COPY(n.title, root, "title");
    COPY(n.text, root, "text");
    n.kind = pa_proto_nkind(jstr(root, "kind"));
    const char *lvl = jstr(root, "level");
    if (lvl) {
        n.level = pa_proto_level(lvl);
    } else if (n.kind == PA_NK_FAILED) {
        n.level = PA_LEVEL_ERROR;
    } else if (n.kind == PA_NK_NEEDS_APPROVAL || n.kind == PA_NK_NEEDS_INPUT) {
        n.level = PA_LEVEL_ATTENTION;
    }
    n.at = jint(root, "at", 0, 0, EPOCH_MAX);
    if (!n.title[0] && !n.text[0]) {
        return; /* nothing to show */
    }
    pa_model_push_notify(m, &n);
}

static void handle_settings(pa_model_t *m, const cJSON *root)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(root, "values");
    if (!cJSON_IsObject(v)) {
        return;
    }
    for (int b = 0; b < PA_SET_COUNT; b++) {
        const cJSON *x = cJSON_GetObjectItemCaseSensitive(v, pa_settings_key(b));
        long val;
        if (cJSON_IsBool(x)) {
            val = cJSON_IsTrue(x) ? 1 : 0;
        } else if (cJSON_IsNumber(x) && !isnan(x->valuedouble)) {
            double d = x->valuedouble;
            val = d < -1e6 ? -1000000L : d > 1e6 ? 1000000L : (long)d;
        } else {
            continue;
        }
        pa_settings_apply(&m->settings, b, val);
        m->settings_dirty |= (uint16_t)(1u << b);
    }
    m->changed |= PA_CH_SETTINGS;
}

static void handle_respond_result(pa_model_t *m, const cJSON *root)
{
    pa_respond_result_t *r = &m->resp;
    COPY(r->request, root, "request");
    r->ok = jbool(root, "ok", false);
    COPY(r->error, root, "error");
    r->count++;
    m->changed |= PA_CH_RESPOND;
}

pa_vintent_t pa_proto_vintent(const char *s)
{
    static const pa_enum_entry_t k[] = {
        {"reply", PA_VI_REPLY}, {"answer", PA_VI_ANSWER}, {"status", PA_VI_STATUS}, {"new", PA_VI_NEW},
    };
    return (pa_vintent_t)LOOKUP(k, s, PA_VI_NONE);
}

const char *pa_proto_vintent_name(pa_vintent_t i)
{
    static const char *const names[] = {"auto", "reply", "answer", "status", "new"};
    return (unsigned)i < 5 ? names[i] : "auto";
}

/* hello.voice: {"stt":true,"tts":true,"actions":["reply","answer","status","new"]}; absent = no voice. */
static void apply_voice_caps(pa_model_t *m, const cJSON *root)
{
    pa_voice_rx_t *v = &m->voice;
    const cJSON *o = cJSON_GetObjectItemCaseSensitive(root, "voice");
    bool was = v->enabled;
    uint8_t was_actions = v->actions;
    v->enabled = cJSON_IsObject(o);
    v->stt = v->enabled && jbool(o, "stt", true);
    v->tts = v->enabled && jbool(o, "tts", false);
    v->actions = 0;
    const cJSON *a = v->enabled ? cJSON_GetObjectItemCaseSensitive(o, "actions") : NULL;
    const cJSON *it;
    if (!cJSON_IsArray(a)) {
        a = NULL;
    }
    cJSON_ArrayForEach(it, a)
    {
        pa_vintent_t i = cJSON_IsString(it) ? pa_proto_vintent(it->valuestring) : PA_VI_NONE;
        if (i != PA_VI_NONE) {
            v->actions |= (uint8_t)PA_VI_BIT(i);
        }
    }
    if (v->enabled && !v->stt) {
        v->enabled = false; /* nothing to talk to */
    }
    if (was != v->enabled || was_actions != v->actions) {
        m->changed |= PA_CH_VOICE;
    }
}

static void handle_voice(pa_model_t *m, const cJSON *root, pa_frame_t f)
{
    pa_voice_rx_t *v = &m->voice;
    COPY(v->id, root, "id");
    COPY(v->text, root, "text");
    if (f == PA_FRAME_VOICE_TRANSCRIPT || f == PA_FRAME_VOICE_REPLY) {
        COPY(v->mode, root, "mode");
    }
    if (f == PA_FRAME_VOICE_TRANSCRIPT) {
        v->last = PA_VF_TRANSCRIPT;
        v->intent = pa_proto_vintent(jstr(root, "intent"));
        const cJSON *t = cJSON_GetObjectItemCaseSensitive(root, "target");
        COPY(v->target_task, t, "task");
        COPY(v->target_title, t, "title");
        v->n_actions = 0;
        const cJSON *it;
        const cJSON *acts = cJSON_GetObjectItemCaseSensitive(root, "actions");
        if (!cJSON_IsArray(acts)) {
            acts = NULL;
        }
        cJSON_ArrayForEach(it, acts)
        {
            if (v->n_actions >= PA_VOICE_ACTIONS) {
                break;
            }
            pa_option_t *a = &v->actions_v[v->n_actions];
            const char *id = jstr(it, "id");
            if (!id || !id[0] || strlen(id) >= sizeof(a->id)) {
                continue; /* a confirm must echo the id exactly */
            }
            COPY(a->id, it, "id");
            COPY(a->label, it, "label");
            if (!a->label[0]) {
                pa_strlcpy_utf8(a->label, a->id, sizeof(a->label));
            }
            v->n_actions++;
        }
        copy_offer(v->offer, root);
        v->n_projects = 0;
        const cJSON *projs = cJSON_GetObjectItemCaseSensitive(root, "projects");
        if (!cJSON_IsArray(projs)) {
            projs = NULL;
        }
        cJSON_ArrayForEach(it, projs)
        {
            if (v->n_projects >= PA_VOICE_PROJECTS) {
                break;
            }
            pa_vproject_t *p = &v->projects[v->n_projects];
            const char *id = jstr(it, "id");
            if (!id || !id[0] || strlen(id) >= sizeof(p->id)) {
                continue;
            }
            COPY(p->id, it, "id");
            COPY(p->name, it, "name");
            if (!p->name[0]) {
                pa_strlcpy_utf8(p->name, p->id, sizeof(p->name));
            }
            v->n_projects++;
        }
    } else if (f == PA_FRAME_VOICE_REPLY) {
        v->last = PA_VF_REPLY;
    } else {
        v->last = PA_VF_RESULT;
        v->ok = jbool(root, "ok", false);
        COPY(v->error, root, "error");
    }
    v->count++;
    m->changed |= PA_CH_VOICE;
}

static void handle_audio(pa_model_t *m, const cJSON *root, bool start)
{
    pa_voice_rx_t *v = &m->voice;
    v->audio_on = start;
    if (start) {
        v->audio_rate = (uint32_t)jint(root, "rate", 16000, 8000, 48000);
    }
    v->audio_count++;
    m->changed |= PA_CH_VOICE;
}

static void apply_offset(pa_model_t *m, const cJSON *root)
{
    const cJSON *o = cJSON_GetObjectItemCaseSensitive(root, "utc_offset");
    if (cJSON_IsNumber(o)) {
        pa_model_set_utc_offset(m, (int)jint(root, "utc_offset", 0, -100000, 100000));
    }
}

static pa_frame_t frame_type(const char *t)
{
    static const pa_enum_entry_t k_frames[] = {
        {"hello", PA_FRAME_HELLO}, {"state", PA_FRAME_STATE}, {"task", PA_FRAME_TASK},
        {"task.del", PA_FRAME_TASK_DEL}, {"quota", PA_FRAME_QUOTA}, {"notify", PA_FRAME_NOTIFY},
        {"ping", PA_FRAME_PING}, {"ota", PA_FRAME_OTA}, {"settings", PA_FRAME_SETTINGS},
        {"respond.result", PA_FRAME_RESPOND_RESULT}, {"voice.transcript", PA_FRAME_VOICE_TRANSCRIPT},
        {"voice.reply", PA_FRAME_VOICE_REPLY}, {"voice.result", PA_FRAME_VOICE_RESULT},
        {"audio.start", PA_FRAME_AUDIO_START}, {"audio.end", PA_FRAME_AUDIO_END},
    };
    return (pa_frame_t)LOOKUP(k_frames, t, PA_FRAME_NONE);
}

pa_rx_result_t pa_proto_handle(pa_model_t *m, const char *json, size_t len, uint32_t uptime_ms, pa_frame_t *kind)
{
    if (kind) {
        *kind = PA_FRAME_NONE;
    }
    if (!json || len == 0) {
        m->frames_bad++;
        return PA_RX_BAD_JSON;
    }
    if (len > PA_MAX_FRAME_BYTES) {
        m->frames_bad++;
        return PA_RX_TOO_LARGE;
    }
    if (!depth_ok(json, len)) {
        m->frames_bad++;
        return PA_RX_BAD_JSON;
    }
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!root) {
        m->frames_bad++;
        return PA_RX_BAD_JSON;
    }
    pa_rx_result_t res = PA_RX_OK;
    const char *t = cJSON_IsObject(root) ? jstr(root, "t") : NULL;
    if (!t) {
        res = PA_RX_BAD_FRAME;
        m->frames_bad++;
        goto out;
    }
    pa_frame_t f = frame_type(t);
    if (kind) {
        *kind = f;
    }
    switch (f) {
    case PA_FRAME_HELLO:
        m->bridge_v = (uint8_t)jint(root, "v", 1, 0, 255);
        pa_model_sync_clock(m, jint(root, "now", 0, 0, EPOCH_MAX), uptime_ms);
        apply_offset(m, root);
        apply_envs(m, root);
        apply_voice_caps(m, root);
        break;
    case PA_FRAME_STATE:
        m->seq = (uint32_t)jint(root, "seq", m->seq, 0, UINT32_MAX);
        handle_state(m, root);
        break;
    case PA_FRAME_TASK: {
        pa_task_t tmp;
        if (decode_task(cJSON_GetObjectItemCaseSensitive(root, "task"), &tmp)) {
            pa_model_upsert_task(m, &tmp, true);
        } else {
            res = PA_RX_BAD_FRAME;
        }
        break;
    }
    case PA_FRAME_TASK_DEL: {
        const char *id = jstr(root, "id");
        if (id) {
            pa_model_delete_task(m, id);
        }
        break;
    }
    case PA_FRAME_QUOTA: {
        pa_quota_t tmp;
        if (decode_quota(cJSON_GetObjectItemCaseSensitive(root, "quota"), &tmp)) {
            pa_model_upsert_quota(m, &tmp);
        } else {
            res = PA_RX_BAD_FRAME;
        }
        break;
    }
    case PA_FRAME_NOTIFY:
        handle_notify(m, root);
        break;
    case PA_FRAME_PING:
        pa_model_sync_clock(m, jint(root, "now", 0, 0, EPOCH_MAX), uptime_ms);
        apply_offset(m, root);
        break;
    case PA_FRAME_SETTINGS:
        handle_settings(m, root);
        break;
    case PA_FRAME_RESPOND_RESULT:
        if (jstr(root, "request")) {
            handle_respond_result(m, root);
        } else {
            res = PA_RX_BAD_FRAME;
        }
        break;
    case PA_FRAME_VOICE_TRANSCRIPT:
    case PA_FRAME_VOICE_REPLY:
    case PA_FRAME_VOICE_RESULT:
        if (jstr(root, "id")) {
            handle_voice(m, root, f);
        } else {
            res = PA_RX_BAD_FRAME;
        }
        break;
    case PA_FRAME_AUDIO_START:
    case PA_FRAME_AUDIO_END:
        handle_audio(m, root, f == PA_FRAME_AUDIO_START);
        break;
    case PA_FRAME_OTA:  /* reserved: handled by firmware/main later */
    case PA_FRAME_NONE:
    default:
        res = PA_RX_IGNORED;
        break;
    }
    if (res == PA_RX_BAD_FRAME) {
        m->frames_bad++;
    } else {
        m->frames_ok++;
    }
out:
    cJSON_Delete(root);
    return res;
}

/* ---- encoders ---------------------------------------------------------------------------- */

static size_t finish(int r, size_t n)
{
    return (r > 0 && (size_t)r < n) ? (size_t)r : 0;
}

static bool is_hex32(const char *s)
{
    if (!s || strlen(s) != 32) {
        return false;
    }
    for (; *s; s++) {
        if (!((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f'))) {
            return false;
        }
    }
    return true;
}

size_t pa_proto_fmt_hello(char *buf, size_t n, const pebble_board_info_t *info, const char *device_id,
                          const char *uid, uint32_t gen)
{
    char dev[48], board[48], fw[48], v2[96] = "";
    pa_json_escape(dev, sizeof(dev), device_id ? device_id : "pebble");
    pa_json_escape(board, sizeof(board), info->board_id ? info->board_id : "unknown");
    pa_json_escape(fw, sizeof(fw), info->fw_version ? info->fw_version : "0.0.0");
    if (is_hex32(uid)) {
        snprintf(v2, sizeof(v2), ",\"device_id\":\"%s\",\"gen\":%" PRIu32 ",\"tv\":2", uid, gen);
    }
    int r = snprintf(buf, n,
                     "{\"t\":\"hello\",\"v\":%d,\"device\":\"%s\",\"board\":\"%s\",\"fw\":\"%s\","
                     "\"w\":%u,\"h\":%u,\"shape\":\"%s\"%s}",
                     PA_PROTO_VERSION, dev, board, fw, (unsigned)info->width, (unsigned)info->height,
                     info->shape == PEBBLE_SHAPE_ROUND ? "round" : "rect", v2);
    return finish(r, n);
}

size_t pa_proto_fmt_pong(char *buf, size_t n)
{
    return finish(snprintf(buf, n, "{\"t\":\"pong\"}"), n);
}

size_t pa_proto_fmt_ack(char *buf, size_t n, const char *notify_id)
{
    char id[PA_ID_SZ * 6];
    pa_json_escape(id, sizeof(id), notify_id ? notify_id : "");
    return finish(snprintf(buf, n, "{\"t\":\"ack\",\"id\":\"%s\"}", id), n);
}

size_t pa_proto_fmt_focus(char *buf, size_t n, const char *task_id_or_null)
{
    if (!task_id_or_null || !task_id_or_null[0]) {
        return finish(snprintf(buf, n, "{\"t\":\"focus\",\"task\":null}"), n);
    }
    char id[PA_ID_SZ * 6];
    pa_json_escape(id, sizeof(id), task_id_or_null);
    return finish(snprintf(buf, n, "{\"t\":\"focus\",\"task\":\"%s\"}", id), n);
}

size_t pa_proto_fmt_respond(char *buf, size_t n, const char *task_id, const char *request_id, const char *option_id,
                            const char *offer)
{
    char t[PA_ID_SZ * 6], r[PA_ID_SZ * 6], o[PA_OPT_ID_SZ * 6];
    if (!task_id || !request_id || !option_id || !request_id[0] || !option_id[0] || !is_hex32(offer)) {
        return 0;
    }
    pa_json_escape(t, sizeof(t), task_id);
    pa_json_escape(r, sizeof(r), request_id);
    pa_json_escape(o, sizeof(o), option_id);
    return finish(snprintf(buf, n,
                           "{\"t\":\"respond\",\"task\":\"%s\",\"request\":\"%s\",\"option\":\"%s\",\"offer\":\"%s\"}",
                           t, r, o, offer),
                  n);
}

size_t pa_proto_fmt_status(char *buf, size_t n, int batt, bool charging, int rssi, uint32_t uptime_s)
{
    int r;
    if (batt >= 0) {
        r = snprintf(buf, n, "{\"t\":\"status\",\"batt\":%d,\"charging\":%s,\"rssi\":%d,\"uptime\":%" PRIu32 "}",
                     batt, charging ? "true" : "false", rssi, uptime_s);
    } else {
        r = snprintf(buf, n, "{\"t\":\"status\",\"rssi\":%d,\"uptime\":%" PRIu32 "}", rssi, uptime_s);
    }
    return finish(r, n);
}

size_t pa_proto_fmt_voice_start(char *buf, size_t n, const char *id, pa_vintent_t mode, const char *task)
{
    char i[PA_ID_SZ * 6], t[PA_ID_SZ * 6];
    if (!id || !id[0]) {
        return 0;
    }
    pa_json_escape(i, sizeof(i), id);
    if (task && task[0]) {
        pa_json_escape(t, sizeof(t), task);
        return finish(snprintf(buf, n, "{\"t\":\"voice.start\",\"id\":\"%s\",\"mode\":\"%s\",\"task\":\"%s\"}", i,
                               pa_proto_vintent_name(mode), t),
                      n);
    }
    return finish(
        snprintf(buf, n, "{\"t\":\"voice.start\",\"id\":\"%s\",\"mode\":\"%s\"}", i, pa_proto_vintent_name(mode)), n);
}

size_t pa_proto_fmt_voice_end(char *buf, size_t n, const char *id, bool cancel)
{
    char i[PA_ID_SZ * 6];
    if (!id || !id[0]) {
        return 0;
    }
    pa_json_escape(i, sizeof(i), id);
    return finish(snprintf(buf, n, "{\"t\":\"voice.%s\",\"id\":\"%s\"}", cancel ? "cancel" : "end", i), n);
}

size_t pa_proto_fmt_voice_confirm(char *buf, size_t n, const char *id, const char *action, const char *project,
                                  const char *offer)
{
    char i[PA_ID_SZ * 6], a[PA_OPT_ID_SZ * 6], p[PA_ID_SZ * 6 + 16] = "", of[48] = "";
    if (!id || !id[0] || !action || !action[0]) {
        return 0;
    }
    pa_json_escape(i, sizeof(i), id);
    pa_json_escape(a, sizeof(a), action);
    if (project && project[0]) {
        char e[PA_ID_SZ * 6];
        pa_json_escape(e, sizeof(e), project);
        snprintf(p, sizeof(p), ",\"project\":\"%s\"", e);
    }
    if (is_hex32(offer)) {
        snprintf(of, sizeof(of), ",\"offer\":\"%s\"", offer);
    }
    return finish(snprintf(buf, n, "{\"t\":\"voice.confirm\",\"id\":\"%s\",\"action\":\"%s\"%s%s}", i, a, p, of), n);
}
