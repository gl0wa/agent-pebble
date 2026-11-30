/* Private interfaces between the ws_amoled_175c board modules. SPDX-License-Identifier: MIT */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "cJSON.h"
#include "driver/i2c_master.h"
#include "esp_err.h"
#include "pebble_hal.h"

/* ES8311 speaker (cues, streamed PCM) and ES7210 microphone (board_audio.c). volume_cb returns
 * 0..100 at play time; kv_cb reads integer tuning keys (mic_ch, mic_pga, mic_gain). */
esp_err_t board_audio_init(i2c_master_bus_handle_t bus, int (*volume_cb)(void), int (*kv_cb)(const char *, int));
void board_audio_play(pebble_sound_t s);
uint32_t board_audio_played(void);
bool board_audio_has_mic(void);
bool board_audio_mic(bool on);                   /* hal->mic_capture */
uint8_t board_audio_mic_level(void);             /* hal->mic_level */
void board_audio_stream(bool on, uint32_t rate); /* hal->audio_stream */
void board_audio_rx(const uint8_t *data, size_t len);
void board_audio_set_sink(bool (*sink)(const void *pcm, size_t len));
void board_audio_json(cJSON *a);

/* QMI8658 pick-up detection (board_imu.c). Call at 25 Hz; returns true when a wake should fire. */
esp_err_t board_imu_init(i2c_master_bus_handle_t bus);
bool board_imu_poll(bool enabled);
void board_imu_json(cJSON *o);
bool board_imu_reg(uint8_t reg, int val, uint8_t *out); /* debug: write (val >= 0) then read one register */
