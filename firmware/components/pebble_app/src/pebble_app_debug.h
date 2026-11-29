/*
 * Test/simulator hooks into the app core. Not part of the firmware contract: firmware should
 * not call these. Same threading rules as pebble_app.h.
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>

#include "pa_model.h"

#ifdef __cplusplus
extern "C" {
#endif

void pebble_app_debug_show_page(int page); /* 0 home, 1 tasks, 2 quotas */
bool pebble_app_debug_open_detail(const char *task_id); /* NULL = first task in list order */
void pebble_app_debug_dismiss(void); /* dismiss (and ack) every queued notification */
const pa_model_t *pebble_app_debug_model(void);
bool pebble_app_debug_is_dimmed(void);

#ifdef __cplusplus
}
#endif
