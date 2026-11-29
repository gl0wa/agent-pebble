/* SPDX-License-Identifier: MIT */
#include "png_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl.h"
#include "src/libs/lodepng/lodepng.h"

#define MASK_GREY 0x22

bool img_from_rgb565(img_t *out, const uint16_t *px, unsigned w, unsigned h, unsigned stride_px, bool round_mask)
{
    out->w = w;
    out->h = h;
    out->rgb = malloc((size_t)w * h * 3);
    if (!out->rgb) {
        return false;
    }
    /* Circle of diameter min(w,h) centred; compare squared distances in half-pixel units. */
    int64_t cx2 = (int64_t)w, cy2 = (int64_t)h, d = (int64_t)(w < h ? w : h);
    for (unsigned y = 0; y < h; y++) {
        for (unsigned x = 0; x < w; x++) {
            uint8_t *o = &out->rgb[((size_t)y * w + x) * 3];
            if (round_mask) {
                int64_t dx = 2 * (int64_t)x + 1 - cx2, dy = 2 * (int64_t)y + 1 - cy2;
                if (dx * dx + dy * dy > d * d) {
                    o[0] = o[1] = o[2] = MASK_GREY;
                    continue;
                }
            }
            uint16_t c = px[(size_t)y * stride_px + x];
            uint8_t r = (uint8_t)((c >> 11) & 0x1F), g = (uint8_t)((c >> 5) & 0x3F), b = (uint8_t)(c & 0x1F);
            o[0] = (uint8_t)((r << 3) | (r >> 2));
            o[1] = (uint8_t)((g << 2) | (g >> 4));
            o[2] = (uint8_t)((b << 3) | (b >> 2));
        }
    }
    return true;
}

bool img_save_png(const img_t *img, const char *path)
{
    unsigned char *png = NULL;
    size_t sz = 0;
    if (lodepng_encode24(&png, &sz, img->rgb, img->w, img->h) != 0) {
        return false;
    }
    FILE *f = fopen(path, "wb");
    bool ok = f && fwrite(png, 1, sz, f) == sz;
    if (f) {
        fclose(f);
    }
    lv_free(png);
    return ok;
}

bool img_load_png(img_t *out, const char *path)
{
    memset(out, 0, sizeof(*out));
    FILE *f = fopen(path, "rb");
    if (!f) {
        return false;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *buf = malloc((size_t)sz);
    bool ok = buf && fread(buf, 1, (size_t)sz, f) == (size_t)sz;
    fclose(f);
    /* LVGL's lodepng decodes into an lv_draw_buf_t (packed RGB24 here) and needs LVGL running. */
    bool own_lv = !lv_is_initialized();
    if (own_lv) {
        lv_init();
    }
    unsigned char *res = NULL;
    if (ok && lodepng_decode24(&res, &out->w, &out->h, buf, (size_t)sz) == 0 && res) {
        lv_draw_buf_t *db = (lv_draw_buf_t *)res;
        out->rgb = malloc((size_t)out->w * out->h * 3);
        memcpy(out->rgb, db->data, (size_t)out->w * out->h * 3);
        lv_draw_buf_destroy(db);
    } else {
        ok = false;
    }
    if (own_lv) {
        lv_deinit();
    }
    free(buf);
    return ok;
}

void img_free(img_t *img)
{
    free(img->rgb);
    img->rgb = NULL;
}

static int px_diff(const uint8_t *a, const uint8_t *b)
{
    int m = 0;
    for (int c = 0; c < 3; c++) {
        int d = abs((int)a[c] - (int)b[c]);
        m = d > m ? d : m;
    }
    return m;
}

long img_diff(const img_t *a, const img_t *b, int tol)
{
    if (a->w != b->w || a->h != b->h) {
        return -1;
    }
    long n = 0;
    for (size_t i = 0; i < (size_t)a->w * a->h; i++) {
        n += px_diff(&a->rgb[i * 3], &b->rgb[i * 3]) > tol;
    }
    return n;
}

bool img_save_diff(const img_t *a, const img_t *b, int tol, const char *path)
{
    if (a->w != b->w || a->h != b->h) {
        return false;
    }
    img_t d = {malloc((size_t)a->w * a->h * 3), a->w, a->h};
    for (size_t i = 0; i < (size_t)a->w * a->h; i++) {
        uint8_t *o = &d.rgb[i * 3];
        if (px_diff(&a->rgb[i * 3], &b->rgb[i * 3]) > tol) {
            o[0] = 255;
            o[1] = 0;
            o[2] = 255;
        } else {
            for (int c = 0; c < 3; c++) {
                o[c] = a->rgb[i * 3 + c] / 3;
            }
        }
    }
    bool ok = img_save_png(&d, path);
    img_free(&d);
    return ok;
}

bool img_contact_sheet(img_t *out, const img_t *imgs, int n, int cols, int gap)
{
    unsigned cw = 0, ch = 0;
    for (int i = 0; i < n; i++) {
        cw = imgs[i].w > cw ? imgs[i].w : cw;
        ch = imgs[i].h > ch ? imgs[i].h : ch;
    }
    int rows = (n + cols - 1) / cols;
    out->w = (unsigned)(cols * (int)cw + (cols + 1) * gap);
    out->h = (unsigned)(rows * (int)ch + (rows + 1) * gap);
    out->rgb = calloc((size_t)out->w * out->h, 3);
    if (!out->rgb) {
        return false;
    }
    memset(out->rgb, 0x10, (size_t)out->w * out->h * 3);
    for (int i = 0; i < n; i++) {
        unsigned ox = (unsigned)(gap + (i % cols) * ((int)cw + gap)) + (cw - imgs[i].w) / 2;
        unsigned oy = (unsigned)(gap + (i / cols) * ((int)ch + gap)) + (ch - imgs[i].h) / 2;
        for (unsigned y = 0; y < imgs[i].h; y++) {
            memcpy(&out->rgb[((size_t)(oy + y) * out->w + ox) * 3], &imgs[i].rgb[(size_t)y * imgs[i].w * 3],
                   (size_t)imgs[i].w * 3);
        }
    }
    return true;
}
