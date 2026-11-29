/* Desktop implementation of pebble_hal_t. SPDX-License-Identifier: MIT */
#pragma once

#include <stdbool.h>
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
