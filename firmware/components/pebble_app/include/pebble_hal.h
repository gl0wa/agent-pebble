/*
 * AgentPebble hardware abstraction layer.
 *
 * Implemented once per board (firmware/components/board_*) and once by the desktop
 * simulator (sim/). The platform-independent app core (pebble_app) only talks to the
 * outside world through this struct. Keep it small; add optional capabilities as
 * nullable function pointers rather than new required ones.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PEBBLE_SHAPE_ROUND = 0, /* e.g. Waveshare 1.75C, 466x466 */
    PEBBLE_SHAPE_RECT = 1,  /* e.g. M5Stack CoreS3 SE / Core2, 320x240 */
} pebble_shape_t;

typedef struct {
    const char *board_id;    /* stable id, e.g. "ws_amoled_175c", "sim_round466" */
    const char *fw_version;  /* semver or git describe */
    uint16_t width;
    uint16_t height;
    pebble_shape_t shape;
    bool has_battery;
    bool has_haptics;
    bool has_speaker;
    bool has_mic;
    bool upper_right_speak_key;
    bool has_imu;
} pebble_board_info_t;

typedef struct {
    int8_t percent;      /* 0..100, -1 if unknown / no battery */
    bool charging;
    bool usb_powered;
} pebble_power_t;

typedef enum {
    PEBBLE_SOUND_NONE = 0,
    PEBBLE_SOUND_DONE,      /* task completed */
    PEBBLE_SOUND_ATTENTION, /* approval / input needed */
    PEBBLE_SOUND_ERROR,     /* task failed */
    PEBBLE_SOUND_TICK,      /* v1.1: very short click (hold-to-confirm feedback); may be ignored */
} pebble_sound_t;

typedef struct pebble_hal {
    pebble_board_info_t info;

    /* Send one text frame (JSON, see docs/protocol.md) to the bridge.
     * Returns false if not connected. May be called from the UI thread; must not block long. */
    bool (*send)(const char *json, size_t len);

    /* Wall clock, Unix epoch seconds. Returns 0 if the clock is not yet synced
     * (the app core also syncs from bridge "hello"/"ping" frames). */
    int64_t (*epoch_s)(void);

    /* Monotonic milliseconds since boot. */
    uint32_t (*uptime_ms)(void);

    /* Display backlight / AMOLED brightness, 0..100. 0 = panel off. */
    void (*set_brightness)(uint8_t percent);

    /* --- Optional (may be NULL) --- */
    void (*get_power)(pebble_power_t *out);
    int8_t (*wifi_rssi)(void);            /* dBm, 0 if unknown */
    void (*play_sound)(pebble_sound_t s); /* short cue; non-blocking */
    void (*haptic)(uint16_t ms);
    /* Persist small settings (brightness, last screen). Return false if unsupported. */
    bool (*kv_set)(const char *key, const char *value);
    bool (*kv_get)(const char *key, char *out, size_t out_len);
    /* v1.1: if the previous boot ended abnormally, return a complete `crash` frame (JSON,
     * docs/protocol.md) once; the app sends it right after `hello`. Return NULL otherwise. */
    const char *(*crash_report)(void);
    /* Optional: start BLE provisioning (may reboot into a provisioning boot). The app calls it
     * after a deliberate user gesture; the firmware reports progress via PEBBLE_CONN_PROVISIONING. */
    void (*start_provisioning)(void);

    /* --- Voice (protocol v1.2, optional; NULL = no voice) ---
     * mic_capture(true): start streaming microphone audio (16 kHz mono PCM16 LE) to the bridge as
     * binary WebSocket frames until mic_capture(false). The app sends voice.start/end around it.
     * Returns false if the mic cannot start. */
    bool (*mic_capture)(bool on);
    /* Current input level 0..100 for a VU meter while capturing (may be NULL). */
    uint8_t (*mic_level)(void);
    /* audio_stream(true, rate): play subsequent binary frames from the bridge (PCM16 mono at `rate`)
     * through the speaker until audio_stream(false, 0). */
    void (*audio_stream)(bool on, uint32_t rate);
    /* v1.1: speaker volume 0..100 from the bridge `settings` (also persisted as kv "volume"). */
    void (*set_volume)(uint8_t percent);
} pebble_hal_t;

#ifdef __cplusplus
}
#endif
