/* Wi-Fi retry policy. SPDX-License-Identifier: MIT */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool fallback;
    uint32_t backoff_s;
} pebble_roam_t;

/* Give the other network a quick chance. Back off only between complete rounds. */
static inline uint32_t pebble_roam_failed(pebble_roam_t *state, bool has_fallback)
{
    state->fallback = has_fallback && !state->fallback;
    if (state->fallback) {
        return 1;
    }
    state->backoff_s = state->backoff_s ? state->backoff_s * 2 : 1;
    if (state->backoff_s > 30) {
        state->backoff_s = 30;
    }
    return state->backoff_s;
}
