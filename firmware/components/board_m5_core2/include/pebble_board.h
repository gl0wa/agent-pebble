/*
 * Board interface implemented by every components/board_<id> (exactly one is built).
 * main/ talks to the hardware only through this header and pebble_hal_t.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include "cJSON.h"
#include "esp_err.h"
#include "lvgl.h"
#include "pebble_hal.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Power rails, buses, panel and touch. Call once, before LVGL starts. */
esp_err_t pebble_board_init(void);

/* Create the LVGL display and input device. Call after lv_init(), holding the LVGL lock. */
lv_display_t *pebble_board_lvgl_init(void);

/* Fill the board-specific parts of the HAL: info, set_brightness, get_power. */
void pebble_board_fill_hal(pebble_hal_t *hal);

/* Called from the LVGL task (lock held) on a short press of the board's button. */
void pebble_board_set_button_cb(void (*cb)(void));

/* Optional: add board diagnostics (PMU voltages, audio, IMU) to a JSON object for GET /info and
 * GET /debug/board. main/ provides a weak empty default, so boards may leave it out. */
void pebble_board_info_json(cJSON *o);

/* Optional, development only: write one register of a named board device when val >= 0, then read
 * it back into *out. Returns false if unsupported. main/ provides a weak default. */
bool pebble_board_debug_reg(const char *dev, uint8_t reg, int val, uint8_t *out);

/* Optional, voice (protocol v1.2): a binary WebSocket payload from the bridge. It is PCM16 for the
 * current `audio.start` stream; the board drops it unless hal->audio_stream(true, …) is active.
 * Called from the WebSocket task; may block briefly (back-pressure) while the jitter buffer is full. */
void pebble_board_audio_rx(const uint8_t *data, size_t len);

/* Optional, voice: where hal->mic_capture sends its PCM16 frames (the bridge WebSocket, as binary
 * frames). The sink copies the data and returns false if it had to drop it. */
void pebble_board_set_mic_sink(bool (*sink)(const void *pcm, size_t len));

/* Optional, voice: a hardware push-to-talk key. Called from the LVGL task (lock held) with
 * pressed=true on press and false on release. main/ provides a weak no-op for boards without one. */
void pebble_board_set_ptt_cb(void (*cb)(bool pressed));

#ifdef __cplusplus
}
#endif
