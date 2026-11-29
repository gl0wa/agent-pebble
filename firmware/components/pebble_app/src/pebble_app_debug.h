/*
 * Test/simulator hooks into the app core. Not part of the firmware contract: firmware should
 * not call these. Same threading rules as pebble_app.h.
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "pa_model.h"

#ifdef __cplusplus
extern "C" {
#endif

void pebble_app_debug_show_page(int page); /* 0 home, 1 tasks, 2 quotas */
bool pebble_app_debug_open_detail(const char *task_id); /* NULL = first task in list order */
void pebble_app_debug_dismiss(void); /* dismiss (and ack) every queued notification */
const pa_model_t *pebble_app_debug_model(void);
bool pebble_app_debug_is_dimmed(void);
int pebble_app_debug_power(void); /* 0 active, 1 dim, 2 ambient, 3 off */
/* Screen centre of option button i in the visible respond panel (notification first, else detail). */
bool pebble_app_debug_option_center(int i, int32_t *x, int32_t *y);
/* Screen centre of subagent row i in task detail (scrolls it into view). */
bool pebble_app_debug_child_center(int i, int32_t *x, int32_t *y);
const char *pebble_app_debug_detail_task(void); /* NULL when detail is closed */
void pebble_app_debug_poll_power(void);          /* read hal->get_power now (sim battery changes) */
const char *pebble_app_debug_battery_text(void); /* Home battery label ("85%", "Full"), NULL if hidden */
bool pebble_app_debug_battery_charging(void);    /* the charging bolt is shown */
bool pebble_app_debug_ambient_battery(void);     /* the ambient low-battery cell is shown */
int pebble_app_debug_prov_sheet(void);           /* 0 none, 1 asking, 2 starting */
bool pebble_app_debug_prov_shown(void);          /* the provisioning (QR/PIN) screen is up */
const char *pebble_app_debug_prov_payload(void); /* QR payload, "" if none */
int pebble_app_debug_voice_state(void);          /* PA_V_* (pa_ui.h) */
/* Screen centre of the mic button (0 Home, 1 detail) / of voice project chip i, if shown. */
bool pebble_app_debug_mic_center(int which, int32_t *x, int32_t *y);
bool pebble_app_debug_voice_project_center(int i, int32_t *x, int32_t *y);

#ifdef __cplusplus
}
#endif
