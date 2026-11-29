/*
 * Tunables. Compile-time defaults (override with -D) and optional runtime overrides read
 * through hal->kv_get at init (keys in brackets, decimal strings).
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifndef PEBBLE_CFG_BRIGHTNESS
#define PEBBLE_CFG_BRIGHTNESS 80 /* [bright] active brightness, 1..100 */
#endif
#ifndef PEBBLE_CFG_DIM_BRIGHTNESS
#define PEBBLE_CFG_DIM_BRIGHTNESS 12 /* [dim] brightness when idle-dimmed */
#endif
#ifndef PEBBLE_CFG_DIM_AFTER_S
#define PEBBLE_CFG_DIM_AFTER_S 300 /* [dim_s] inactivity before dimming, 0 = never */
#endif
#ifndef PEBBLE_CFG_OFF_AFTER_S
#define PEBBLE_CFG_OFF_AFTER_S 1800 /* [off_s] inactivity before panel off (not while someone needs you), 0 = never */
#endif
#ifndef PEBBLE_CFG_SHIFT_PERIOD_S
#define PEBBLE_CFG_SHIFT_PERIOD_S 120 /* [shift_s] burn-in pixel shift period, 0 = off */
#endif
#ifndef PEBBLE_CFG_SHIFT_PX
#define PEBBLE_CFG_SHIFT_PX 3 /* [shift_px] max shift in each direction */
#endif
#ifndef PEBBLE_CFG_TOAST_MS
#define PEBBLE_CFG_TOAST_MS 6000 /* [toast_ms] auto-dismiss for info/completed notifications */
#endif
#ifndef PEBBLE_CFG_RECENT_S
#define PEBBLE_CFG_RECENT_S 1800 /* failures/completions younger than this count as "recent" on Home */
#endif
#ifndef PEBBLE_CFG_STATUS_PERIOD_S
#define PEBBLE_CFG_STATUS_PERIOD_S 60 /* device `status` frame period while connected, 0 = off */
#endif
#ifndef PEBBLE_CFG_ANIM_PERIOD_MS
#define PEBBLE_CFG_ANIM_PERIOD_MS 33 /* ambient animation tick (~30 fps) */
#endif

typedef struct {
    uint8_t bright;
    uint8_t dim;
    uint16_t dim_after_s;
    uint16_t off_after_s;
    uint16_t shift_period_s;
    uint8_t shift_px;
    uint16_t toast_ms;
    uint16_t recent_s;
    uint16_t status_period_s;
    bool sound;  /* [sound] 0/1 */
    bool haptic; /* [haptic] 0/1 */
} pa_config_t;
