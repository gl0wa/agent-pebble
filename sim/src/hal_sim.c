/* SPDX-License-Identifier: MIT */
#include "hal_sim.h"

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
    static const char *names[] = {"none", "done", "attention", "error"};
    if (!s_quiet) {
        printf("[hal] sound %s\n", (unsigned)s < 4 ? names[s] : "?");
    }
}

static void sim_haptic(uint16_t ms)
{
    if (!s_quiet) {
        printf("[hal] haptic %ums\n", ms);
    }
}

static void sim_power(pebble_power_t *out)
{
    out->percent = 87;
    out->charging = false;
    out->usb_powered = true;
}

static int8_t sim_rssi(void) { return -52; }

static bool sim_kv_get(const char *key, char *out, size_t out_len)
{
    if (strcmp(key, "device_id") == 0) {
        snprintf(out, out_len, "pebble-sim");
        return true;
    }
    return false;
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
    snprintf(s_board_id, sizeof(s_board_id), "sim_%s", board->name);
    memset(&s_hal, 0, sizeof(s_hal));
    s_hal.info.board_id = s_board_id;
    s_hal.info.fw_version = "0.1.0-sim";
    s_hal.info.width = board->w;
    s_hal.info.height = board->h;
    s_hal.info.shape = board->shape;
    s_hal.info.has_speaker = true;
    s_hal.send = sim_send;
    s_hal.epoch_s = sim_epoch;
    s_hal.uptime_ms = sim_uptime;
    s_hal.set_brightness = sim_brightness;
    s_hal.get_power = sim_power;
    s_hal.wifi_rssi = sim_rssi;
    s_hal.play_sound = sim_sound;
    s_hal.haptic = sim_haptic;
    s_hal.kv_get = sim_kv_get;
    return &s_hal;
}

uint8_t hal_sim_brightness(void) { return s_bright; }
uint32_t hal_sim_tx_count(void) { return s_tx; }
const char *hal_sim_last_tx(void) { return s_last_tx; }
