/*
 * Fixture replay (protocol/fixtures/NAME.jsonl). Each line is either
 *   {"after_ms":N,"frame":{...}}             a bridge frame, N ms after the previous line
 *   {"after_ms":N,"sim":{"conn":"searching","detail":"..."}}   simulator-only control
 *   {"after_ms":N,"sim":{"ota":42}} / {"sim":{"button":true}} / {"sim":{"wake":"pickup"}}
 *   {"after_ms":N,"sim":{"crash":{...crash frame...}}}   the HAL reports this crash at the next connect
 *   {"after_ms":N,"sim":{"power":{"percent":15,"charging":false,"usb":false}}}  battery (percent -1 =
 *        unknown; {"battery":false} = a board without one); the app re-reads it immediately
 *   {"after_ms":N,"raw":"{not json"}         verbatim bytes (robustness tests; simulator only)
 *   {...}                                    a bare frame (after_ms = 0)
 * Bridges replaying fixtures read only `frame` and ignore `sim` lines.
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { SCEN_FRAME, SCEN_CONN, SCEN_OTA, SCEN_BUTTON, SCEN_WAKE, SCEN_CRASH, SCEN_POWER } scen_kind_t;

typedef struct {
    uint32_t at_ms; /* absolute, from scenario start */
    scen_kind_t kind;
    char *json;
    size_t len;
    int conn;
    char detail[48];
    int ota;
    int batt;           /* SCEN_POWER: percent (-1 unknown), -2 = no battery */
    bool charging, usb;
} scen_event_t;

typedef struct {
    scen_event_t *ev;
    size_t n, cap, next;
    bool sets_conn_at_start;
    int bad_lines;
    char path[512];
} scenario_t;

bool scenario_load(scenario_t *s, const char *path);
void scenario_free(scenario_t *s);
/* Rewind; connects the app unless the scenario starts with its own `sim.conn`. */
void scenario_start(scenario_t *s);
/* Deliver every event due at `rel_ms` (ms since start). Returns the number delivered. */
size_t scenario_step(scenario_t *s, uint32_t rel_ms);
bool scenario_done(const scenario_t *s);
uint32_t scenario_duration(const scenario_t *s);
