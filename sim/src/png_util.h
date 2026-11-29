/* PNG helpers for screenshots (LVGL's bundled lodepng). SPDX-License-Identifier: MIT */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t *rgb; /* w*h*3, owned (free with img_free) */
    unsigned w, h;
} img_t;

/* Convert an RGB565 frame to RGB888. With `round_mask`, pixels outside the inscribed circle
 * are painted dark grey so the panel clipping is visible. */
bool img_from_rgb565(img_t *out, const uint16_t *px, unsigned w, unsigned h, unsigned stride_px, bool round_mask);
bool img_save_png(const img_t *img, const char *path);
bool img_load_png(img_t *out, const char *path);
void img_free(img_t *img);

/* Number of pixels whose max channel difference exceeds `tol`. Returns -1 on size mismatch. */
long img_diff(const img_t *a, const img_t *b, int tol);
/* Write a visual diff (changed pixels in magenta over a dimmed copy of `a`). */
bool img_save_diff(const img_t *a, const img_t *b, int tol, const char *path);

/* Tile images into a grid with `cols` columns and a gap; images are centred in max-size cells. */
bool img_contact_sheet(img_t *out, const img_t *imgs, int n, int cols, int gap);
