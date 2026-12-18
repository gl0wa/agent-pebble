/* SPDX-License-Identifier: MIT */
#include "hal_sim.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static const sim_board_t k_boards[] = {
    {"round466", 466, 466, PEBBLE_SHAPE_ROUND},
    {"rect320x240", 320, 240, PEBBLE_SHAPE_RECT},
};

const sim_board_t *sim_board_find(const char *name)
{
    for (size_t i = 0; i < sizeof(k_boards) / sizeof(k_boards[0]); i++) {
        if (strcmp(k_boards[i].name, name) == 0) {
            return &k_boards[i];
        }
    }
    return NULL;
}

static bool s_fake, s_quiet;
static uint32_t s_clock;
static uint8_t s_bright = 100;
static uint32_t s_tx;
static char s_last_tx[512];
static char s_tx_log[8192]; /* every frame sent, newline-separated (tests) */
static uint32_t s_sounds, s_haptics;
static uint8_t s_volume = 255;
static char s_crash[512];
static uint32_t s_prov_calls;
static bool s_prov_pending;
static bool s_crash_sent;

#define KV_N 32
static char s_kv_key[KV_N][24], s_kv_val[KV_N][32];
static int s_kv_n;
static uint32_t s_kv_writes;
static char s_board_id[32];

void sim_clock_set(uint32_t ms) { s_clock = ms; }
uint32_t sim_clock_get(void) { return s_clock; }

static uint32_t real_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u);
}

static bool sim_send(const char *json, size_t len)
{
    s_tx++;
    size_t n = len < sizeof(s_last_tx) - 1 ? len : sizeof(s_last_tx) - 1;
    memcpy(s_last_tx, json, n);
    s_last_tx[n] = 0;
    size_t used = strlen(s_tx_log);
    if (used + n + 2 < sizeof(s_tx_log)) {
        memcpy(s_tx_log + used, json, n);
        s_tx_log[used + n] = '\n';
        s_tx_log[used + n + 1] = 0;
    }
    if (!s_quiet) {
        printf("[tx] %.*s\n", (int)len, json);
        fflush(stdout);
    }
    return true;
}

static int64_t sim_epoch(void)
{
    return s_fake ? 0 : (int64_t)time(NULL);
}

static uint32_t sim_uptime(void)
{
    return s_fake ? s_clock : real_ms();
}

static void sim_brightness(uint8_t pct)
{
    if (pct != s_bright && !s_quiet) {
        printf("[hal] brightness %u\n", pct);
    }
    s_bright = pct;
}

static void sim_sound(pebble_sound_t s)
{
    static const char *names[] = {"none", "done", "attention", "error", "tick"};
    s_sounds++;
    if (!s_quiet) {
        printf("[hal] sound %s\n", (unsigned)s < 5 ? names[s] : "?");
    }
}

static void sim_haptic(uint16_t ms)
{
    s_haptics++;
    if (!s_quiet) {
        printf("[hal] haptic %ums\n", ms);
    }
}

/* Battery: settable from fixtures (`sim.power`), pebble_shot (`batt=`) and pebble_sim (g / j keys).
 * It survives hal_sim_init so a shot can set it before the app boots; reset with hal_sim_power_reset. */
static pebble_power_t s_power = {.percent = 87, .charging = false, .usb_powered = false};
static bool s_has_battery = true;

static void sim_power(pebble_power_t *out)
{
    *out = s_power;
}

static int8_t sim_rssi(void) { return -52; }

static int kv_find(const char *key)
{
    for (int i = 0; i < s_kv_n; i++) {
        if (strcmp(s_kv_key[i], key) == 0) {
            return i;
        }
    }
    return -1;
}

/* In-memory kv store (lost on exit). The firmware persists to NVS instead. */
static bool sim_kv_set(const char *key, const char *value)
{
    int i = kv_find(key);
    if (i < 0) {
        if (s_kv_n >= KV_N) {
            return false;
        }
        i = s_kv_n++;
        snprintf(s_kv_key[i], sizeof(s_kv_key[i]), "%s", key);
    }
    snprintf(s_kv_val[i], sizeof(s_kv_val[i]), "%s", value);
    s_kv_writes++;
    if (!s_quiet) {
        printf("[hal] kv %s=%s\n", key, value);
    }
    return true;
}

static bool sim_kv_get(const char *key, char *out, size_t out_len)
{
    int i = kv_find(key);
    if (i >= 0) {
        snprintf(out, out_len, "%s", s_kv_val[i]);
        return true;
    }
    if (strcmp(key, "device_id") == 0) {
        snprintf(out, out_len, "pebble-sim");
        return true;
    }
    return false;
}

static void sim_volume(uint8_t v)
{
    s_volume = v;
}

/* The firmware would reboot into BLE provisioning; the simulators fake that with a connection
 * change a moment later (see hal_sim_take_prov_request). */
static void sim_start_provisioning(void)
{
    s_prov_calls++;
    s_prov_pending = true;
    if (!s_quiet) {
        printf("[hal] start_provisioning\n");
    }
}

static const char *sim_crash(void)
{
    if (!s_crash[0] || s_crash_sent) {
        return NULL;
    }
    s_crash_sent = true;
    return s_crash;
}

/* ---- voice ---- */
static bool s_mic_on, s_audio_on;
static int s_meter = -1;

void hal_sim_set_mic_level(int level)
{
    s_meter = level;
}
static uint32_t s_mic_t0, s_mic_frames, s_audio_starts, s_audio_drops;
static int16_t s_pcm[640];

static bool sim_mic_capture(bool on)
{
    if (on && !s_mic_on) {
        s_mic_t0 = sim_uptime();
    } else if (!on && s_mic_on) {
        uint32_t ms = sim_uptime() - s_mic_t0;
        s_mic_frames += ms / 40;
        /* What the device would stream: a 220 Hz sine at -12 dBFS (kept only to exercise the path). */
        for (int i = 0; i < 640; i++) {
            s_pcm[i] = (int16_t)(8192.0 * sin(2.0 * M_PI * 220.0 * i / 16000.0));
        }
    }
    s_mic_on = on;
    if (!s_quiet) {
        printf("[hal] mic %s\n", on ? "on" : "off");
    }
    return true;
}

static uint8_t sim_mic_level(void)
{
    if (!s_mic_on) {
        return 0;
    }
    if (s_meter >= 0) {
        return (uint8_t)s_meter;
    }
    /* Syllable-like swell: 0..90 at ~3 Hz. */
    double t = (sim_uptime() - s_mic_t0) / 1000.0;
    double v = 45.0 + 45.0 * sin(2.0 * M_PI * 3.0 * t);
    return (uint8_t)(v < 0 ? 0 : v);
}

static void sim_audio_stream(bool on, uint32_t rate)
{
    if (on) {
        s_audio_starts++;
    } else if (rate) {
        s_audio_drops++;
    }
    s_audio_on = on;
    if (!s_quiet) {
        printf("[hal] audio_stream %s %u\n", on ? "on" : "off", (unsigned)rate);
    }
}

static pebble_hal_t s_hal;

const pebble_hal_t *hal_sim_init(const sim_board_t *board, bool fake_clock, bool quiet)
{
    s_fake = fake_clock;
    s_quiet = quiet;
    s_clock = 0;
    s_tx = 0;
    s_last_tx[0] = 0;
    s_bright = 100;
    s_tx_log[0] = 0;
    s_sounds = s_haptics = 0;
    s_volume = 255;
    s_crash[0] = 0;
    s_crash_sent = false;
    s_prov_calls = 0;
    s_prov_pending = false;
    s_mic_on = s_audio_on = false;
    s_meter = -1;
    s_mic_frames = s_audio_starts = s_audio_drops = 0;
    snprintf(s_board_id, sizeof(s_board_id), "sim_%s", board->name);
    memset(&s_hal, 0, sizeof(s_hal));
    s_hal.info.board_id = s_board_id;
    s_hal.info.fw_version = "0.1.0-sim";
    s_hal.info.width = board->w;
    s_hal.info.height = board->h;
    s_hal.info.shape = board->shape;
    s_hal.info.has_speaker = true;
    s_hal.info.upper_right_speak_key = !strcmp(board->name, "round466");
    s_hal.info.has_haptics = true;
    s_hal.info.has_battery = s_has_battery;
    s_hal.info.has_imu = true;
    s_hal.info.has_mic = true;
    s_hal.send = sim_send;
    s_hal.epoch_s = sim_epoch;
    s_hal.uptime_ms = sim_uptime;
    s_hal.set_brightness = sim_brightness;
    s_hal.get_power = sim_power;
    s_hal.wifi_rssi = sim_rssi;
    s_hal.play_sound = sim_sound;
    s_hal.haptic = sim_haptic;
    s_hal.kv_get = sim_kv_get;
    s_hal.kv_set = sim_kv_set;
    s_hal.set_volume = sim_volume;
    s_hal.crash_report = sim_crash;
    s_hal.start_provisioning = sim_start_provisioning;
    s_hal.mic_capture = sim_mic_capture;
    s_hal.mic_level = sim_mic_level;
    s_hal.audio_stream = sim_audio_stream;
    return &s_hal;
}

uint8_t hal_sim_brightness(void) { return s_bright; }
uint32_t hal_sim_tx_count(void) { return s_tx; }
const char *hal_sim_last_tx(void) { return s_last_tx; }

const char *hal_sim_tx_log(void) { return s_tx_log; }
void hal_sim_tx_log_clear(void) { s_tx_log[0] = 0; }
uint32_t hal_sim_sound_count(void) { return s_sounds; }
uint32_t hal_sim_haptic_count(void) { return s_haptics; }
uint8_t hal_sim_volume(void) { return s_volume; }
uint32_t hal_sim_kv_writes(void) { return s_kv_writes; }
void hal_sim_kv_reset(void) { s_kv_n = 0; s_kv_writes = 0; }
bool hal_sim_kv_lookup(const char *key, char *out, size_t n) { return sim_kv_get(key, out, n); }
void hal_sim_kv_preset(const char *key, const char *value)
{
    bool q = s_quiet;
    s_quiet = true;
    sim_kv_set(key, value);
    s_quiet = q;
    s_kv_writes--;
}
void hal_sim_set_crash(const char *json)
{
    snprintf(s_crash, sizeof(s_crash), "%s", json ? json : "");
    s_crash_sent = false;
}
uint32_t hal_sim_prov_calls(void) { return s_prov_calls; }
bool hal_sim_take_prov_request(void)
{
    bool p = s_prov_pending;
    s_prov_pending = false;
    return p;
}
void hal_sim_set_provisioning_hook(bool on) { s_hal.start_provisioning = on ? sim_start_provisioning : NULL; }
bool hal_sim_mic_on(void) { return s_mic_on; }
uint32_t hal_sim_mic_frames(void) { return s_mic_frames; }
uint32_t hal_sim_audio_starts(void) { return s_audio_starts; }
bool hal_sim_audio_on(void) { return s_audio_on; }
uint32_t hal_sim_audio_drops(void) { return s_audio_drops; }
void hal_sim_set_voice_hooks(bool on)
{
    s_hal.mic_capture = on ? sim_mic_capture : NULL;
    s_hal.mic_level = on ? sim_mic_level : NULL;
    s_hal.audio_stream = on ? sim_audio_stream : NULL;
    s_hal.info.has_mic = on;
}
void hal_sim_set_power(int percent, bool charging, bool usb)
{
    s_power.percent = (int8_t)(percent < -1 ? -1 : percent > 100 ? 100 : percent);
    s_power.charging = charging;
    s_power.usb_powered = usb;
}
void hal_sim_set_has_battery(bool on)
{
    s_has_battery = on;
    s_hal.info.has_battery = on;
}
void hal_sim_power_reset(void)
{
    hal_sim_set_power(87, false, false);
    hal_sim_set_has_battery(true);
}
pebble_power_t hal_sim_get_power(void) { return s_power; }
