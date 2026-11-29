/* SPDX-License-Identifier: MIT */
#include "scenario.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "hal_sim.h"
#include "pebble_app.h"
#include "pebble_app_debug.h"

static const char *const k_conn_names[] = {"no_wifi",     "searching", "connecting",  "connected",
                                           "auth_failed", "updating",  "provisioning"};
#define N_CONN ((int)(sizeof(k_conn_names) / sizeof(k_conn_names[0])))

static scen_event_t *push(scenario_t *s)
{
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 32;
        s->ev = realloc(s->ev, s->cap * sizeof(scen_event_t));
    }
    scen_event_t *e = &s->ev[s->n++];
    memset(e, 0, sizeof(*e));
    return e;
}

static void parse_line(scenario_t *s, const char *line, uint32_t *t)
{
    cJSON *root = cJSON_Parse(line);
    if (!cJSON_IsObject(root)) {
        fprintf(stderr, "%s: bad line: %.60s\n", s->path, line);
        s->bad_lines++;
        cJSON_Delete(root);
        return;
    }
    const cJSON *after = cJSON_GetObjectItemCaseSensitive(root, "after_ms");
    if (cJSON_IsNumber(after) && after->valuedouble > 0) {
        *t += (uint32_t)after->valuedouble;
    }
    const cJSON *frame = cJSON_GetObjectItemCaseSensitive(root, "frame");
    const cJSON *sim = cJSON_GetObjectItemCaseSensitive(root, "sim");
    const cJSON *raw = cJSON_GetObjectItemCaseSensitive(root, "raw");
    if (!frame && !sim && !raw && cJSON_GetObjectItemCaseSensitive(root, "t")) {
        frame = root;
    }
    if (cJSON_IsString(raw)) {
        /* Verbatim bytes (e.g. deliberately malformed JSON) for robustness scenarios. */
        scen_event_t *e = push(s);
        e->at_ms = *t;
        e->kind = SCEN_FRAME;
        e->len = strlen(raw->valuestring);
        e->json = cJSON_malloc(e->len + 1);
        memcpy(e->json, raw->valuestring, e->len + 1);
    } else if (frame) {
        scen_event_t *e = push(s);
        e->at_ms = *t;
        e->kind = SCEN_FRAME;
        e->json = cJSON_PrintUnformatted(frame);
        e->len = e->json ? strlen(e->json) : 0;
    } else if (cJSON_IsObject(sim)) {
        const cJSON *c = cJSON_GetObjectItemCaseSensitive(sim, "conn");
        const cJSON *o = cJSON_GetObjectItemCaseSensitive(sim, "ota");
        const cJSON *b = cJSON_GetObjectItemCaseSensitive(sim, "button");
        const cJSON *wk = cJSON_GetObjectItemCaseSensitive(sim, "wake");
        const cJSON *cr = cJSON_GetObjectItemCaseSensitive(sim, "crash");
        const cJSON *pw = cJSON_GetObjectItemCaseSensitive(sim, "power");
        if (cJSON_IsString(c)) {
            scen_event_t *e = push(s);
            e->at_ms = *t;
            e->kind = SCEN_CONN;
            e->conn = -1;
            for (int i = 0; i < N_CONN; i++) {
                if (strcmp(c->valuestring, k_conn_names[i]) == 0) {
                    e->conn = i;
                }
            }
            if (e->conn < 0) {
                fprintf(stderr, "%s: unknown sim.conn %s\n", s->path, c->valuestring);
                s->bad_lines++;
                s->n--;
            } else {
                const cJSON *d = cJSON_GetObjectItemCaseSensitive(sim, "detail");
                if (cJSON_IsString(d)) {
                    snprintf(e->detail, sizeof(e->detail), "%s", d->valuestring);
                }
                if (e->at_ms == 0) {
                    s->sets_conn_at_start = true;
                }
            }
        } else if (cJSON_IsNumber(o)) {
            scen_event_t *e = push(s);
            e->at_ms = *t;
            e->kind = SCEN_OTA;
            e->ota = (int)o->valuedouble;
        } else if (cJSON_IsTrue(b)) {
            scen_event_t *e = push(s);
            e->at_ms = *t;
            e->kind = SCEN_BUTTON;
        } else if (cJSON_IsString(wk)) {
            scen_event_t *e = push(s);
            e->at_ms = *t;
            e->kind = SCEN_WAKE;
        } else if (cJSON_IsObject(cr)) {
            scen_event_t *e = push(s);
            e->at_ms = *t;
            e->kind = SCEN_CRASH;
            e->json = cJSON_PrintUnformatted(cr);
            e->len = e->json ? strlen(e->json) : 0;
        } else if (cJSON_IsObject(pw)) {
            scen_event_t *e = push(s);
            e->at_ms = *t;
            e->kind = SCEN_POWER;
            const cJSON *pc = cJSON_GetObjectItemCaseSensitive(pw, "percent");
            e->batt = cJSON_IsNumber(pc) ? (int)pc->valuedouble : -1;
            if (cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(pw, "battery"))) {
                e->batt = -2;
            }
            e->charging = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(pw, "charging"));
            e->usb = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(pw, "usb"));
        } else {
            fprintf(stderr, "%s: unknown sim line\n", s->path);
            s->bad_lines++;
        }
    } else {
        fprintf(stderr, "%s: line has neither frame nor sim\n", s->path);
        s->bad_lines++;
    }
    cJSON_Delete(root);
}

bool scenario_load(scenario_t *s, const char *path)
{
    memset(s, 0, sizeof(*s));
    snprintf(s->path, sizeof(s->path), "%s", path);
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "cannot open %s\n", path);
        return false;
    }
    static char line[64 * 1024];
    uint32_t t = 0;
    while (fgets(line, sizeof(line), f)) {
        size_t l = strlen(line);
        while (l && (line[l - 1] == '\n' || line[l - 1] == '\r' || line[l - 1] == ' ')) {
            line[--l] = 0;
        }
        const char *p = line;
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (!*p || *p == '#') {
            continue;
        }
        parse_line(s, p, &t);
    }
    fclose(f);
    return true;
}

void scenario_free(scenario_t *s)
{
    for (size_t i = 0; i < s->n; i++) {
        cJSON_free(s->ev[i].json);
    }
    free(s->ev);
    memset(s, 0, sizeof(*s));
}

void scenario_start(scenario_t *s)
{
    s->next = 0;
    if (!s->sets_conn_at_start) {
        pebble_app_on_connection(PEBBLE_CONN_CONNECTED, NULL);
    }
}

size_t scenario_step(scenario_t *s, uint32_t rel_ms)
{
    size_t n = 0;
    while (s->next < s->n && s->ev[s->next].at_ms <= rel_ms) {
        scen_event_t *e = &s->ev[s->next++];
        switch (e->kind) {
        case SCEN_FRAME:
            pebble_app_on_message(e->json, e->len);
            break;
        case SCEN_CONN:
            pebble_app_on_connection((pebble_conn_state_t)e->conn, e->detail[0] ? e->detail : NULL);
            break;
        case SCEN_OTA:
            pebble_app_on_ota_progress((uint8_t)(e->ota < 0 ? 0 : e->ota > 100 ? 100 : e->ota));
            break;
        case SCEN_BUTTON:
            pebble_app_on_button();
            break;
        case SCEN_WAKE:
            pebble_app_on_wake(PEBBLE_WAKE_PICKUP);
            break;
        case SCEN_CRASH:
            hal_sim_set_crash(e->json);
            break;
        case SCEN_POWER:
            hal_sim_set_has_battery(e->batt != -2);
            hal_sim_set_power(e->batt < 0 ? -1 : e->batt, e->charging, e->usb);
            pebble_app_debug_poll_power();
            break;
        }
        n++;
    }
    return n;
}

bool scenario_done(const scenario_t *s)
{
    return s->next >= s->n;
}

uint32_t scenario_duration(const scenario_t *s)
{
    return s->n ? s->ev[s->n - 1].at_ms : 0;
}
