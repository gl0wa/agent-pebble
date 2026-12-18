/* IPv4 discovery candidates in network byte order. SPDX-License-Identifier: MIT */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define PEBBLE_ROUTE_MAX 8

typedef struct {
    uint32_t ip;
    uint16_t port;
    bool local;
} pebble_route_t;

typedef struct {
    pebble_route_t items[PEBBLE_ROUTE_MAX];
    unsigned count;
} pebble_routes_t;

static inline void pebble_route_add(pebble_routes_t *routes, uint32_t ip, uint16_t port,
                                    uint32_t station, uint32_t mask)
{
    if (!ip || ip == UINT32_MAX || ip == station || !port) {
        return;
    }
    bool local = mask && ((ip ^ station) & mask) == 0;
    unsigned pos = routes->count;
    for (unsigned i = 0; i < routes->count; i++) {
        const pebble_route_t *r = &routes->items[i];
        if (r->ip == ip && r->port == port) {
            return;
        }
        if (local && !r->local && pos == routes->count) {
            pos = i;
        }
    }
    if (pos == PEBBLE_ROUTE_MAX) {
        return;
    }
    if (routes->count < PEBBLE_ROUTE_MAX) {
        routes->count++;
    }
    for (unsigned i = routes->count - 1; i > pos; i--) {
        routes->items[i] = routes->items[i - 1];
    }
    routes->items[pos] = (pebble_route_t){ip, port, local};
}
