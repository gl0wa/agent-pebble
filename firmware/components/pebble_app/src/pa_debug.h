/*
 * Development diagnostics.
 *  - Touch log (always on): every press/click/release/gesture on an LVGL input device is reported
 *    to the bridge as a protocol `log` frame (rate-limited), so touch can be verified remotely.
 *  - With -DPEBBLE_APP_DEBUG_FRAMES: a non-protocol `{"t":"_dbg","mask":N}` frame for remote
 *    navigation during performance work, and a once-a-second invalidation report (`log` frame).
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

void pa_debug_init(void);
/* Returns true if the frame was a debug frame and has been consumed. */
bool pa_debug_frame(const char *json, size_t len);
