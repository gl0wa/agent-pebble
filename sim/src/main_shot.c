/*
 * pebble_shot: headless, deterministic renderer. A fake clock drives LVGL ticks and the app's
 * uptime, so "scenario X at time t" always produces the same pixels.
 *
 *   pebble_shot --scenario protocol/fixtures/busy.jsonl --t 4000 --out busy.png [--board rect320x240]
 *               [--page 1] [--detail first|<task id>] [--dismiss]
 *   shots.txt options: page=N detail=ID dismiss button speak act=MS hold=OPT:MS[@AT] kid=N wake press=X,Y:MS
 *                      batt=85|15|40c|100u|none|unknown
 *                      mic=0|1:MS (hold the Home / detail mic button)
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
#include <time.h>

#include "hal_sim.h"
#include "lvgl.h"
#include "src/draw/lv_draw_private.h"
#include "src/misc/lv_area_private.h"
#include "src/core/lv_obj_class_private.h"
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
    bool button, speak;
    int32_t act_ms;      /* -1 = t_ms - 700 */
    int hold_opt;        /* -1 = none: press option button N for hold_ms */
    uint32_t hold_ms;
    uint32_t hold_at;    /* hold=OPT:MS@AT starts the hold at AT instead of act time */
    int kid;             /* -1 = none: tap subagent row N in detail */
    bool wake;           /* pebble_app_on_wake(PICKUP) at act time */
    int32_t press_x, press_y; /* press=X,Y:MS a raw touch at act time (press_ms 0 = none) */
    uint32_t press_ms;
    char batt[12];       /* batt=85 | 15 | 40c (charging) | 100u (USB) | none | unknown */
    int mic;             /* -1 = none: hold mic button 0 (Home) / 1 (detail) for mic_ms */
    uint32_t mic_ms;
} shot_t;

/* Scripted touch: pressed at (x, y) while from <= t < to. */
static struct {
    int32_t x, y;
    uint32_t from, to;
} s_touch;

static void touch_read(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    uint32_t t = sim_clock_get();
    bool on = t >= s_touch.from && t < s_touch.to;
    data->point.x = s_touch.x;
    data->point.y = s_touch.y;
    data->state = on ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static uint16_t *s_fb;

static uint32_t fake_tick(void)
{
    return sim_clock_get();
}

static uint64_t s_px_flushed;
static uint32_t s_frames;

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    (void)px;
    s_px_flushed += (uint64_t)lv_area_get_width(a) * (uint64_t)lv_area_get_height(a);
    if (lv_display_flush_is_last(d)) {
        s_frames++;
    }
    lv_display_flush_ready(d);
}

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/* Benchmark: after the shot's actions, run `bench_ms` more simulated ms and report the CPU time
 * spent in lv_timer_handler and how many pixels were redrawn per frame. */
static uint32_t s_bench_ms;

/* Draw-task census for --bench: per task type, how many tasks and clipped pixels per frame, and
 * how many tasks had a bounding box much larger than their clip (big shapes redrawn for a sliver). */
static const char *const k_task_names[] = {"none", "fill", "border", "shadow", "letter", "label", "image",
                                           "layer", "line", "arc", "triangle", "mask_rect", "mask_bmp", "blur",
                                           "vector", "?", "3d"};
#define N_TT 17
static uint64_t s_tt_n[N_TT], s_tt_px[N_TT], s_tt_big[N_TT];
static bool s_census;

static void census_cb(lv_event_t *e)
{
    if (!s_census) {
        return;
    }
    lv_draw_task_t *t = lv_event_get_draw_task(e);
    unsigned ty = (unsigned)lv_draw_task_get_type(t);
    if (ty >= N_TT) {
        ty = N_TT - 1;
    }
    lv_area_t clip;
    if (!lv_area_intersect(&clip, &t->area, &t->clip_area)) {
        return;
    }
    s_tt_n[ty]++;
    if (getenv("PEBBLE_CENSUS_LABELS") && lv_obj_check_type(lv_event_get_current_target(e), &lv_label_class)) {
        fprintf(stderr, "label @%u: %s\n", (unsigned)sim_clock_get(), lv_label_get_text(lv_event_get_current_target(e)));
    }
    s_tt_px[ty] += (uint64_t)lv_area_get_size(&clip);
    if (lv_area_get_size(&t->area) > 8 * lv_area_get_size(&clip) && lv_area_get_size(&t->area) > 40000) {
        s_tt_big[ty]++;
        if (getenv("PEBBLE_CENSUS_DEBUG") && s_tt_big[ty] < 4) {
            lv_obj_t *o = lv_event_get_current_target(e);
            fprintf(stderr, "big %s task: obj %p class %s parent-class %s area %dx%d\n", k_task_names[ty], (void *)o,
                    lv_obj_get_class(o)->name ? lv_obj_get_class(o)->name : "?",
                    lv_obj_get_parent(o) && lv_obj_get_class(lv_obj_get_parent(o))->name
                        ? lv_obj_get_class(lv_obj_get_parent(o))->name : "-",
                    (int)lv_area_get_width(&t->area), (int)lv_area_get_height(&t->area));
        }
    }
}

static void census_attach(lv_obj_t *o)
{
    lv_obj_add_flag(o, LV_OBJ_FLAG_SEND_DRAW_TASK_EVENTS);
    lv_obj_add_event_cb(o, census_cb, LV_EVENT_DRAW_TASK_ADDED, NULL);
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++) {
        census_attach(lv_obj_get_child(o, (int32_t)i));
    }
}
static bool s_partial;

static void log_cb(lv_log_level_t level, const char *buf)
{
    (void)level;
    fputs(buf, stderr);
}

static int render(const shot_t *s_in, img_t *out, bool quiet)
{
    shot_t sh = *s_in, *s = &sh;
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
    static uint8_t *stripe;
    if (s_partial && s_bench_ms) {
        /* Device-like: 48-line partial stripes (screenshots still need DIRECT mode). */
        uint32_t sb = (uint32_t)b->w * 48u * 2u;
        stripe = realloc(stripe, sb);
        lv_display_set_buffers(disp, stripe, NULL, sb, LV_DISPLAY_RENDER_MODE_PARTIAL);
    } else {
        lv_display_set_buffers(disp, s_fb, NULL, (uint32_t)bytes, LV_DISPLAY_RENDER_MODE_DIRECT);
    }
    lv_display_set_flush_cb(disp, flush_cb);
    memset(&s_touch, 0, sizeof(s_touch));
    lv_indev_t *touch = lv_indev_create();
    lv_indev_set_type(touch, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(touch, touch_read);
    lv_indev_set_display(touch, disp);

    hal_sim_kv_reset(); /* every shot boots with empty flash */
    hal_sim_power_reset();
    if (s->batt[0]) {
        if (strcmp(s->batt, "none") == 0) {
            hal_sim_set_has_battery(false);
        } else if (strcmp(s->batt, "unknown") == 0) {
            hal_sim_set_power(-1, false, false);
        } else {
            hal_sim_set_power(atoi(s->batt), strchr(s->batt, 'c') != NULL, strchr(s->batt, 'u') != NULL);
        }
    }
    pebble_app_init(disp, hal);
    scenario_start(&sc);

    /* UI actions happen shortly before the capture so their transitions have settled. */
    uint32_t act_at = s->act_ms >= 0 ? (uint32_t)s->act_ms : s->t_ms > 700 ? s->t_ms - 700 : 0;
    bool acted = false;
    uint32_t prov_at = 0;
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

            if (s->speak) {
                pebble_app_on_speak();
            }
            if (s->button) {
                pebble_app_on_button();
            }
            if (s->wake) {
                pebble_app_on_wake(PEBBLE_WAKE_PICKUP);
            }
            lv_timer_handler();
            int32_t x, y;
            if (s->hold_opt >= 0 && !s->hold_at) {
                if (pebble_app_debug_option_center(s->hold_opt, &x, &y)) {
                    s_touch.x = x;
                    s_touch.y = y;
                    s_touch.from = t + 40;
                    s_touch.to = t + 40 + s->hold_ms;
                } else {
                    fprintf(stderr, "%s: no option button %d\n", s->name, s->hold_opt);
                }
            }
            if (s->press_ms) {
                s_touch.x = s->press_x;
                s_touch.y = s->press_y;
                s_touch.from = t + 40;
                s_touch.to = t + 40 + s->press_ms;
            }
            if (s->mic >= 0) {
                if (pebble_app_debug_mic_center(s->mic, &x, &y)) {
                    s_touch.x = x;
                    s_touch.y = y;
                    s_touch.from = t + 40;
                    s_touch.to = t + 40 + s->mic_ms;
                } else {
                    fprintf(stderr, "%s: no mic button %d\n", s->name, s->mic);
                }
            }
            if (s->kid >= 0) {
                if (pebble_app_debug_child_center(s->kid, &x, &y)) {
                    s_touch.x = x;
                    s_touch.y = y;
                    s_touch.from = t + 40;
                    s_touch.to = t + 120;
                } else {
                    fprintf(stderr, "%s: no subagent row %d\n", s->name, s->kid);
                }
            }
        }
        if (acted && s->dismiss) {
            pebble_app_debug_dismiss(); /* keep overlays away from the capture */
        }
        if (s->hold_at && t >= s->hold_at && s->hold_opt >= 0) {
            int32_t hx, hy;
            if (pebble_app_debug_option_center(s->hold_opt, &hx, &hy)) {
                s_touch.x = hx;
                s_touch.y = hy;
                s_touch.from = t + 5;
                s_touch.to = t + 5 + s->hold_ms;
            } else {
                fprintf(stderr, "%s: no option button %d at %u ms\n", s->name, s->hold_opt, (unsigned)t);
            }
            s->hold_at = 0;
        }
        if (hal_sim_take_prov_request()) {
            prov_at = t + 400; /* the device "reboots" into provisioning */
        }
        if (prov_at && t >= prov_at) {
            prov_at = 0;
            pebble_app_on_connection(PEBBLE_CONN_PROVISIONING, HAL_SIM_PROV_DETAIL);
        }
        lv_timer_handler();
        if (t == s->t_ms) {
            break;
        }
    }
    if (s_bench_ms) {
        census_attach(lv_screen_active());
        census_attach(lv_layer_top());
        memset(s_tt_n, 0, sizeof(s_tt_n));
        memset(s_tt_px, 0, sizeof(s_tt_px));
        memset(s_tt_big, 0, sizeof(s_tt_big));
        s_census = true;
        s_px_flushed = 0;
        s_frames = 0;
        double cpu = 0;
        uint32_t t0 = s->t_ms;
        for (uint32_t t = t0; t < t0 + s_bench_ms; t += STEP_MS) {
            sim_clock_set(t);
            scenario_step(&sc, t);
            double a0 = now_s();
            lv_timer_handler();
            cpu += now_s() - a0;
        }
        double px_per_frame = s_frames ? (double)s_px_flushed / s_frames : 0;
        printf("bench %-22s %-11s frames %4u (%5.1f/s sim)  px/frame %7.0f (%4.1f%% of screen)  cpu %6.2f ms/frame\n",
               s->name, s->board, s_frames, s_frames * 1000.0 / s_bench_ms, px_per_frame,
               100.0 * px_per_frame / ((double)b->w * b->h), s_frames ? cpu * 1000 / s_frames : 0);
        for (int i = 0; i < N_TT && s_frames; i++) {
            if (s_tt_n[i]) {
                printf("      %-9s %6.1f tasks/frame %8.0f px/frame  %5.1f big-bbox/frame\n", k_task_names[i],
                       (double)s_tt_n[i] / s_frames, (double)s_tt_px[i] / s_frames, (double)s_tt_big[i] / s_frames);
            }
        }
        s_census = false;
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

static void shot_defaults(shot_t *s)
{
    memset(s, 0, sizeof(*s));
    s->page = -1;
    s->act_ms = -1;
    s->hold_opt = -1;
    s->kid = -1;
    s->mic = -1;
}

static bool parse_shot_line(char *line, shot_t *s)
{
    shot_defaults(s);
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
        } else if (strcmp(tok[i], "speak") == 0) {
            s->speak = true;
        } else if (strcmp(tok[i], "button") == 0) {
            s->button = true;
        } else if (strncmp(tok[i], "act=", 4) == 0) {
            s->act_ms = atoi(tok[i] + 4);
        } else if (strncmp(tok[i], "hold=", 5) == 0) { /* hold=OPTION:MS */
            s->hold_opt = atoi(tok[i] + 5);
            const char *c = strchr(tok[i], ':');
            s->hold_ms = c ? (uint32_t)strtoul(c + 1, NULL, 10) : 1500;
            const char *at = strchr(tok[i], '@');
            s->hold_at = at ? (uint32_t)strtoul(at + 1, NULL, 10) : 0;
        } else if (strncmp(tok[i], "kid=", 4) == 0) {
            s->kid = atoi(tok[i] + 4);
        } else if (strncmp(tok[i], "press=", 6) == 0) { /* press=X,Y:MS */
            int x = 0, y = 0;
            unsigned ms = 0;
            if (sscanf(tok[i] + 6, "%d,%d:%u", &x, &y, &ms) == 3) {
                s->press_x = x;
                s->press_y = y;
                s->press_ms = ms;
            }
        } else if (strncmp(tok[i], "mic=", 4) == 0) { /* mic=WHICH:MS */
            s->mic = atoi(tok[i] + 4);
            const char *c = strchr(tok[i], ':');
            s->mic_ms = c ? (uint32_t)strtoul(c + 1, NULL, 10) : 1500;
        } else if (strncmp(tok[i], "batt=", 5) == 0) {
            snprintf(s->batt, sizeof(s->batt), "%s", tok[i] + 5);
        } else if (strcmp(tok[i], "wake") == 0) {
            s->wake = true;
        } else {
            fprintf(stderr, "unknown shot option %s\n", tok[i]);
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
            shot_t s;
            shot_defaults(&s);
            s.t_ms = dur + 1500;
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
    shot_t s;
    shot_defaults(&s);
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
        } else if (strcmp(a, "--partial") == 0) {
            s_partial = true;
        } else if (ARG("--bench")) {
            s_bench_ms = (uint32_t)strtoul(v, NULL, 10);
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
