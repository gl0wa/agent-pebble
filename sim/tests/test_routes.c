/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include "pebble_routes.h"

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "failed: %s\n", #expr); return 1; } } while (0)

int main(void)
{
    pebble_routes_t routes = {0};
    const uint32_t station = 0x010200c0, mask = 0x00ffffff;
    pebble_route_add(&routes, station, 8787, station, mask);
    pebble_route_add(&routes, 0, 8787, station, mask);
    pebble_route_add(&routes, 1, 0, station, mask);
    CHECK(!routes.count);
    for (unsigned i = 1; i <= 20; i++) {
        pebble_route_add(&routes, i, 8787, station, mask);
    }
    CHECK(routes.count == PEBBLE_ROUTE_MAX);
    pebble_route_add(&routes, 0x020200c0, 8787, station, mask);
    pebble_route_add(&routes, 0x020200c0, 8787, station, mask);
    pebble_route_add(&routes, 0x030200c0, 8787, station, mask);
    CHECK(routes.count == PEBBLE_ROUTE_MAX);
    CHECK(routes.items[0].ip == 0x020200c0 && routes.items[1].ip == 0x030200c0);
    CHECK(routes.items[2].ip == 1 && !routes.items[2].local);
    return 0;
}
