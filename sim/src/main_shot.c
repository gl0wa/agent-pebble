/*
 * pebble_shot: headless, deterministic renderer. A fake clock drives LVGL ticks and the app's
 * uptime, so "scenario X at time t" always produces the same pixels.
 *
 *   pebble_shot --scenario protocol/fixtures/busy.jsonl --t 4000 --out busy.png [--board rect320x240]
 *               [--page 1] [--detail first|<task id>] [--dismiss]
 *   pebble_shot --shots sim/shots.txt [--check | --update] [--out-dir DIR] [--sheet sheet.png] [--only NAME]
 *   pebble_shot --lint-fixtures protocol/fixtures
 *
 * SPDX-License-Identifier: MIT
 */
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "hal_sim.h"
#include "lvgl.h"
#include "pebble_app.h"
#include "pebble_app_debug.h"
#include "png_util.h"
#include "scenario.h"

#define STEP_MS 5
#define TOL_CHANNEL 24       /* per-channel tolerance (float trig / compiler differences) */
#define TOL_PIXELS_PPM 1500  /* allowed differing pixels, parts per million (0.15 %) */

typedef struct {
    char name[64];
    char board[32];
    char scenario[256];
    uint32_t t_ms;
    int page;            /* -1 = leave */
    char detail[32];     /* "" = none, "first" or a task id */
    bool dismiss;
    bool button;
} shot_t;

static uint16_t *s_fb;

static uint32_t fake_tick(void)
{
    return sim_clock_get();
}

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    (void)a;
    (void)px;
    lv_display_flush_ready(d);
}

static void log_cb(lv_log_level_t level, const char *buf)
{
    (void)level;
    fputs(buf, stderr);
}

static int render(const shot_t *s, img_t *out, bool quiet)
{
    const sim_board_t *b = sim_board_find(s->board);
    if (!b) {
        fprintf(stderr, "unknown board %s\n", s->board);
        return 2;
    }
    scenario_t sc;
    if (!scenario_load(&sc, s->scenario)) {
        return 2;
    }

    lv_init();
    lv_log_register_print_cb(log_cb);
    sim_clock_set(0);
    lv_tick_set_cb(fake_tick);
    const pebble_hal_t *hal = hal_sim_init(b, true, quiet);

    size_t bytes = (size_t)b->w * b->h * 2;
    s_fb = calloc(1, bytes);
    lv_display_t *disp = lv_display_create(b->w, b->h);
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(disp, s_fb, NULL, (uint32_t)bytes, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(disp, flush_cb);

    pebble_app_init(disp, hal);
    scenario_start(&sc);

    /* UI actions happen shortly before the capture so their transitions have settled. */
    uint32_t act_at = s->t_ms > 700 ? s->t_ms - 700 : 0;
    bool acted = false;
    for (uint32_t t = 0;; t += STEP_MS) {
        if (t > s->t_ms) {
            t = s->t_ms;
        }
        sim_clock_set(t);
        scenario_step(&sc, t);
        if (!acted && t >= act_at) {
            acted = true;
            if (s->page >= 0) {
                pebble_app_debug_show_page(s->page);
            }
            if (s->detail[0]) {
                if (!pebble_app_debug_open_detail(strcmp(s->detail, "first") == 0 ? NULL : s->detail)) {
                    fprintf(stderr, "%s: no task %s\n", s->name, s->detail);
                }
            }

            if (s->button) {
                pebble_app_on_button();
            }
        }
        if (acted && s->dismiss) {
            pebble_app_debug_dismiss(); /* keep overlays away from the capture */
        }
        lv_timer_handler();
        if (t == s->t_ms) {
            break;
        }
    }
    lv_refr_now(disp);
    bool ok = img_from_rgb565(out, s_fb, b->w, b->h, b->w, b->shape == PEBBLE_SHAPE_ROUND);
    lv_deinit();
    free(s_fb);
    s_fb = NULL;
    scenario_free(&sc);
    return ok ? 0 : 2;
}

static void mkdirs(const char *path)
{
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
}

static bool parse_shot_line(char *line, shot_t *s)
{
    memset(s, 0, sizeof(*s));
    s->page = -1;
    char *tok[16];
    int n = 0;
    for (char *p = strtok(line, " \t\r\n"); p && n < 16; p = strtok(NULL, " \t\r\n")) {
        tok[n++] = p;
    }
    if (n < 4 || tok[0][0] == '#') {
        return false;
    }
    snprintf(s->name, sizeof(s->name), "%s", tok[0]);
    snprintf(s->board, sizeof(s->board), "%s", tok[1]);
    snprintf(s->scenario, sizeof(s->scenario), "protocol/fixtures/%s.jsonl", tok[2]);
    s->t_ms = (uint32_t)strtoul(tok[3], NULL, 10);
    for (int i = 4; i < n; i++) {
        if (strncmp(tok[i], "page=", 5) == 0) {
            s->page = atoi(tok[i] + 5);
        } else if (strncmp(tok[i], "detail=", 7) == 0) {
            snprintf(s->detail, sizeof(s->detail), "%s", tok[i] + 7);
        } else if (strcmp(tok[i], "dismiss") == 0) {
            s->dismiss = true;
        } else if (strcmp(tok[i], "button") == 0) {
            s->button = true;
        }
    }
    return true;
}

static int run_shots(const char *file, bool check, bool update, const char *out_dir, const char *sheet,
                     const char *only)
{
    FILE *f = fopen(file, "r");
    if (!f) {
        fprintf(stderr, "cannot open %s\n", file);
        return 2;
    }
    static img_t imgs[128];
    int n_imgs = 0, failures = 0, total = 0;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        shot_t s;
        if (!parse_shot_line(line, &s)) {
            continue;
        }
        if (only && strcmp(only, s.name) != 0) {
            continue;
        }
        total++;
        img_t img;
        if (render(&s, &img, true) != 0) {
            failures++;
            continue;
        }
        char path[512], dir[512];
        snprintf(dir, sizeof(dir), "%s/%s", out_dir, s.board);
        mkdirs(dir);
        snprintf(path, sizeof(path), "%s/%s.png", dir, s.name);
        img_save_png(&img, path);

        char ref[512];
        snprintf(ref, sizeof(ref), "sim/ref/%s/%s.png", s.board, s.name);
        if (update) {
            snprintf(dir, sizeof(dir), "sim/ref/%s", s.board);
            mkdirs(dir);
            if (!img_save_png(&img, ref)) {
                fprintf(stderr, "cannot write %s\n", ref);
                failures++;
            } else {
                printf("updated %s\n", ref);
            }
        } else if (check) {
            img_t r;
            if (!img_load_png(&r, ref)) {
                printf("FAIL %-28s missing reference %s (run with --update)\n", s.name, ref);
                failures++;
            } else {
                long d = img_diff(&img, &r, TOL_CHANNEL);
                long limit = (long)img.w * img.h * TOL_PIXELS_PPM / 1000000;
                if (d < 0 || d > limit) {
                    char dp[512];
                    snprintf(dp, sizeof(dp), "%s/%s/%s.diff.png", out_dir, s.board, s.name);
                    img_save_diff(&img, &r, TOL_CHANNEL, dp);
                    printf("FAIL %-28s %ld px differ (limit %ld), diff: %s\n", s.name, d, limit, dp);
                    failures++;
                } else {
                    printf("ok   %-28s %ld px differ\n", s.name, d);
                }
                img_free(&r);
            }
        } else {
            printf("wrote %s\n", path);
        }
        if (sheet && n_imgs < (int)(sizeof(imgs) / sizeof(imgs[0]))) {
            imgs[n_imgs++] = img;
        } else {
            img_free(&img);
        }
    }
    fclose(f);
    if (sheet && n_imgs) {
        img_t cs;
        if (img_contact_sheet(&cs, imgs, n_imgs, 4, 16) && img_save_png(&cs, sheet)) {
            printf("contact sheet: %s\n", sheet);
        }
        img_free(&cs);
    }
    for (int i = 0; i < n_imgs; i++) {
        img_free(&imgs[i]);
    }
    printf("%d/%d shots ok\n", total - failures, total);
    return failures ? 1 : 0;
}

static int lint_fixtures(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d) {
        fprintf(stderr, "cannot open %s: %s\n", dir, strerror(errno));
        return 2;
    }
    int bad = 0, n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        size_t l = strlen(e->d_name);
        if (l < 7 || strcmp(e->d_name + l - 6, ".jsonl") != 0) {
            continue;
        }
        char path[1024];
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        scenario_t sc;
        if (!scenario_load(&sc, path)) {
            bad++;
            continue;
        }
        uint32_t dur = scenario_duration(&sc);
        int lines_bad = sc.bad_lines;
        size_t events = sc.n;
        scenario_free(&sc);
        n++;
        /* Replay end-to-end on both boards: must not crash, must not trip sanitizers. */
        static const char *const boards[] = {"round466", "rect320x240"};
        for (int b = 0; b < 2; b++) {
            shot_t s = {.page = -1, .t_ms = dur + 1500};
            snprintf(s.name, sizeof(s.name), "%s", e->d_name);
            snprintf(s.board, sizeof(s.board), "%s", boards[b]);
            snprintf(s.scenario, sizeof(s.scenario), "%s", path);
            img_t img;
            if (render(&s, &img, true) != 0) {
                bad++;
            } else {
                img_free(&img);
            }
        }
        printf("%s %-28s %3zu events, %6u ms\n", lines_bad ? "FAIL" : "ok  ", e->d_name, events, dur);
        bad += lines_bad;
    }
    closedir(d);
    printf("%d fixtures, %d problems\n", n, bad);
    return (bad || n == 0) ? 1 : 0;
}

static void usage(void)
{
    fprintf(stderr,
            "usage: pebble_shot --scenario F.jsonl --t MS --out OUT.png [--board round466|rect320x240]\n"
            "                   [--page N] [--detail first|ID] [--dismiss] [--button]\n"
            "       pebble_shot --shots sim/shots.txt [--check|--update] [--out-dir DIR] [--sheet PNG] [--only NAME]\n"
            "       pebble_shot --lint-fixtures DIR\n");
}

int main(int argc, char **argv)
{
    shot_t s = {.page = -1};
    snprintf(s.board, sizeof(s.board), "round466");
    snprintf(s.name, sizeof(s.name), "shot");
    const char *out = NULL, *shots = NULL, *out_dir = "sim/build/shots", *sheet = NULL, *only = NULL, *lint = NULL;
    bool check = false, update = false;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v = i + 1 < argc ? argv[i + 1] : NULL;
#define ARG(name) (strcmp(a, name) == 0 && v && (i++, 1))
        if (ARG("--scenario")) {
            snprintf(s.scenario, sizeof(s.scenario), "%s", v);
        } else if (ARG("--board")) {
            snprintf(s.board, sizeof(s.board), "%s", v);
        } else if (ARG("--t")) {
            s.t_ms = (uint32_t)strtoul(v, NULL, 10);
        } else if (ARG("--out")) {
            out = v;
        } else if (ARG("--page")) {
            s.page = atoi(v);
        } else if (ARG("--detail")) {
            snprintf(s.detail, sizeof(s.detail), "%s", v);
        } else if (strcmp(a, "--dismiss") == 0) {
            s.dismiss = true;
        } else if (strcmp(a, "--button") == 0) {
            s.button = true;
        } else if (ARG("--shots")) {
            shots = v;
        } else if (strcmp(a, "--check") == 0) {
            check = true;
        } else if (strcmp(a, "--update") == 0) {
            update = true;
        } else if (ARG("--out-dir")) {
            out_dir = v;
        } else if (ARG("--sheet")) {
            sheet = v;
        } else if (ARG("--only")) {
            only = v;
        } else if (ARG("--lint-fixtures")) {
            lint = v;
        } else {
            usage();
            return 2;
        }
#undef ARG
    }
    if (lint) {
        return lint_fixtures(lint);
    }
    if (shots) {
        return run_shots(shots, check, update, out_dir, sheet, only);
    }
    if (!s.scenario[0] || !out) {
        usage();
        return 2;
    }
    img_t img;
    int r = render(&s, &img, false);
    if (r == 0) {
        r = img_save_png(&img, out) ? 0 : 2;
        img_free(&img);
    }
    return r;
}
