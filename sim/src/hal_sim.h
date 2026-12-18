/* Desktop implementation of pebble_hal_t. SPDX-License-Identifier: MIT */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pebble_hal.h"

typedef struct {
    const char *name; /* "round466" | "rect320x240" */
    uint16_t w, h;
    pebble_shape_t shape;
} sim_board_t;

/* Returns NULL for unknown names. */
const sim_board_t *sim_board_find(const char *name);

/* `fake_clock`: uptime comes from sim_clock_set() (headless, deterministic) instead of the
 * real monotonic clock, and epoch_s() returns 0 so time comes only from bridge frames. */
const pebble_hal_t *hal_sim_init(const sim_board_t *board, bool fake_clock, bool quiet);
void sim_clock_set(uint32_t ms);
uint32_t sim_clock_get(void);

/* Last brightness requested by the app (for the SDL dimming overlay). */
uint8_t hal_sim_brightness(void);
/* Count of frames sent by the app (tests). */
uint32_t hal_sim_tx_count(void);
const char *hal_sim_last_tx(void);
/* Everything sent since init, one frame per line. */
const char *hal_sim_tx_log(void);
void hal_sim_tx_log_clear(void);
uint32_t hal_sim_sound_count(void);
uint32_t hal_sim_haptic_count(void);
uint8_t hal_sim_volume(void); /* 255 = never set */
/* In-memory kv store. It survives hal_sim_init (like flash across reboots); reset explicitly. */
uint32_t hal_sim_kv_writes(void);
void hal_sim_kv_reset(void);
void hal_sim_kv_preset(const char *key, const char *value);
bool hal_sim_kv_lookup(const char *key, char *out, size_t n);
/* Crash frame returned once by crash_report() (simulates an abnormal previous boot). */
void hal_sim_set_crash(const char *json);
/* start_provisioning(): how often it was called; take (and clear) a pending request; remove the
 * hook to test boards without BLE provisioning. */
uint32_t hal_sim_prov_calls(void);
bool hal_sim_take_prov_request(void);
void hal_sim_set_provisioning_hook(bool on);
#define HAL_SIM_PROV_DETAIL "PROV_pebble-sim 246810"
/* Voice (v1.2): the fake mic "captures" a 220 Hz sine (counted as 40 ms frames, nothing is sent)
 * and reports a level that swells like speech. audio_stream calls are recorded. */
bool hal_sim_mic_on(void);
void hal_sim_set_mic_level(int level); /* -1 restores the simulated waveform */
uint32_t hal_sim_mic_frames(void);      /* 40 ms frames the fake mic produced */
uint32_t hal_sim_audio_starts(void);
bool hal_sim_audio_on(void);
uint32_t hal_sim_audio_drops(void);     /* audio_stream(false, 1): stopped early by the user */
void hal_sim_set_voice_hooks(bool on);  /* remove mic_capture etc. (boards without a mic) */
/* Battery reading returned by get_power (-1 = unknown) and info.has_battery. Kept across
 * hal_sim_init; hal_sim_power_reset() restores the default (87 %, on battery). */
void hal_sim_set_power(int percent, bool charging, bool usb);
void hal_sim_set_has_battery(bool on);
void hal_sim_power_reset(void);
pebble_power_t hal_sim_get_power(void);
