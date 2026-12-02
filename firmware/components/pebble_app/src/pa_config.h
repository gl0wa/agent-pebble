/*
 * Tunables: compile-time defaults (override with -D). The user-facing ones are v1.1 `settings`
 * (pa_settings_t in pa_model.h), persisted through hal->kv_set; the rest are device-local and can
 * be overridden at runtime through hal->kv_get. Keys are in brackets; values are decimal strings,
 * booleans 0/1. See README.md "Settings and kv keys".
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* ---- defaults of the bridge-controlled settings (pa_settings_t) ---- */
#ifndef PEBBLE_CFG_BRIGHTNESS
#define PEBBLE_CFG_BRIGHTNESS 80 /* [brightness] active brightness, 1..100 (legacy key: bright) */
#endif
#ifndef PEBBLE_CFG_DIM_AFTER_S
#define PEBBLE_CFG_DIM_AFTER_S 300 /* [dim_s] inactivity before dim / ambient, 0 = never */
#endif
#ifndef PEBBLE_CFG_OFF_AFTER_S
#define PEBBLE_CFG_OFF_AFTER_S 1800 /* [off_s] inactivity before panel off (not while someone needs you), 0 = never */
#endif
#ifndef PEBBLE_CFG_VOLUME
#define PEBBLE_CFG_VOLUME 60 /* [volume] 0..100, passed to hal->set_volume */
#endif
#ifndef PEBBLE_CFG_AMBIENT
#define PEBBLE_CFG_AMBIENT 0 /* [ambient] always-on ambient face instead of dim */
#endif

/* ---- device-local tunables ---- */
#ifndef PEBBLE_CFG_DIM_BRIGHTNESS
#define PEBBLE_CFG_DIM_BRIGHTNESS 12 /* [dim] brightness when idle-dimmed and in ambient mode */
#endif
#ifndef PEBBLE_CFG_QUIET_BRIGHTNESS
#define PEBBLE_CFG_QUIET_BRIGHTNESS 20 /* [quiet_bright] brightness cap during quiet hours */
#endif
#ifndef PEBBLE_CFG_SHIFT_PERIOD_S
#define PEBBLE_CFG_SHIFT_PERIOD_S 120 /* [shift_s] burn-in pixel shift period, 0 = off */
#endif
#ifndef PEBBLE_CFG_SHIFT_PX
#define PEBBLE_CFG_SHIFT_PX 3 /* [shift_px] max shift in each direction */
#endif
#ifndef PEBBLE_CFG_AMBIENT_SHIFT_PX
#define PEBBLE_CFG_AMBIENT_SHIFT_PX 10 /* ambient face roams this far from centre, 1 px per minute */
#endif
#ifndef PEBBLE_CFG_TOAST_MS
#define PEBBLE_CFG_TOAST_MS 6000 /* [toast_ms] auto-dismiss for info/completed notifications */
#endif
#ifndef PEBBLE_CFG_HOLD_MS
#define PEBBLE_CFG_HOLD_MS 1200 /* hold-to-confirm for `respond` (protocol minimum: 1000) */
#endif
#ifndef PEBBLE_CFG_VOICE_HOLD_MS
#define PEBBLE_CFG_VOICE_HOLD_MS 600 /* hold-to-confirm for a voice transcript (the user just spoke it) */
#endif
#ifndef PEBBLE_CFG_RESPOND_TIMEOUT_MS
#define PEBBLE_CFG_RESPOND_TIMEOUT_MS 15000 /* no respond.result by then: show an error */
#endif
#ifndef PEBBLE_CFG_RECENT_S
#define PEBBLE_CFG_RECENT_S 1800 /* failures/completions younger than this count as "recent" on Home */
#endif
#ifndef PEBBLE_CFG_POWER_POLL_S
#define PEBBLE_CFG_POWER_POLL_S 30 /* hal->get_power poll for the battery indicator */
#endif
#ifndef PEBBLE_CFG_AMBIENT_LOW_BATT
#define PEBBLE_CFG_AMBIENT_LOW_BATT 15 /* ambient face shows a battery only below this % */
#endif
#ifndef PEBBLE_CFG_STATUS_PERIOD_S
#define PEBBLE_CFG_STATUS_PERIOD_S 60 /* device `status` frame period while connected, 0 = off */
#endif
#ifndef PEBBLE_CFG_ANIM_PERIOD_MS
#define PEBBLE_CFG_ANIM_PERIOD_MS 33 /* ambient animation tick (~30 fps) */
#endif

typedef struct {
    uint8_t dim;
    uint8_t quiet_bright;
    uint16_t shift_period_s;
    uint8_t shift_px;
    uint16_t toast_ms;
    uint16_t recent_s;
    uint16_t status_period_s;
    bool haptic; /* [haptic] 0/1 */
} pa_config_t;
