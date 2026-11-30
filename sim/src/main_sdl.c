/*
 * pebble_sim: interactive SDL window. Mouse = touch. Replays a fixture, reads frames from
 * stdin (--stdin, one JSON frame per line) and injects test events from the keyboard.
 * SPDX-License-Identifier: MIT
 */
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <SDL2/SDL.h>

#include "hal_sim.h"
#include "lvgl.h"
#include "pebble_app.h"
#include "pebble_app_debug.h"
#include "scenario.h"

static SDL_Keycode s_keys[32];
static volatile int s_nkeys;

static int key_watch(void *ud, SDL_Event *e)
{
    (void)ud;
    if (e->type == SDL_KEYDOWN && !e->key.repeat && s_nkeys < 32) {
        s_keys[s_nkeys++] = e->key.keysym.sym;
    }
    return 1;
}

static void send_frame(const char *json)
{
    printf("[rx] %s\n", json);
    pebble_app_on_message(json, strlen(json));
}

static unsigned s_seq = 9000, s_nid = 900;

static void inject_notify(const char *level, const char *kind, const char *title, const char *text)
{
    char b[512];
    snprintf(b, sizeof(b),
             "{\"t\":\"notify\",\"id\":\"n_sim%u\",\"level\":\"%s\",\"kind\":\"%s\",\"title\":\"%s\",\"text\":\"%s\"}",
             s_nid++, level, kind, title, text);
    send_frame(b);
}

static int64_t sim_now(void)
{
    const pa_model_t *m = pebble_app_debug_model();
    return m->synced ? m->sync_epoch : (int64_t)time(NULL);
}

static void inject_task(const char *phase, const char *provider)
{
    static unsigned n;
    static const char *const titles[] = {"Refactor the tile cache", "Write fixture tests", "Tune breathing curve",
                                         "Port quota card to rect", "Bisect flaky test"};
    char b[512];
    snprintf(b, sizeof(b),
             "{\"t\":\"task\",\"seq\":%u,\"task\":{\"id\":\"t_sim%u\",\"env\":\"mac\",\"project\":\"demo-app\","
             "\"title\":\"%s\",\"phase\":\"%s\",\"provider\":\"%s\",\"model\":\"Model X\",\"started\":%lld}}",
             s_seq++, n, titles[n % 5], phase, provider, (long long)sim_now() - 30);
    n++;
    send_frame(b);
}

/* Move the first task in `from`-phase to `to`. */
static void transition_first(int from_active, const char *to)
{
    const pa_model_t *m = pebble_app_debug_model();
    for (int i = 0; i < m->n_tasks; i++) {
        const pa_task_t *t = &m->tasks[i];
        bool match = from_active ? pa_phase_is_active(t->phase) : pa_phase_is_attention(t->phase);
        if (match) {
            char b[512];
            snprintf(b, sizeof(b),
                     "{\"t\":\"task\",\"seq\":%u,\"task\":{\"id\":\"%s\",\"env\":\"%s\",\"project\":\"%s\","
                     "\"title\":\"%s\",\"phase\":\"%s\",\"provider\":\"%s\",\"model\":\"%s\",\"started\":%lld,"
                     "\"ended\":%lld}}",
                     s_seq++, t->id, t->env, t->project, t->title, to, t->provider, t->model, (long long)t->started,
                     (long long)sim_now());
            send_frame(b);
            return;
        }
    }
    printf("[sim] no matching task\n");
}

static void help(void)
{
    printf("keys: 1 completed  2 approval  3 failed  4 question  5 info toast\n"
           "      a add running task  c complete one  f fail one  p approval on one  r reply (resume)\n"
           "      w no Wi-Fi  s searching  x auth failed  k connected  u OTA update\n"
           "      b button  left/right page  enter dismiss  h help  q quit\n"
           "      o approval with options (hold a button 1.2 s)  y / n answer it ok / with an error\n"
           "      m pick-up wake  e ambient on (dim after 5 s)  z quiet hours now  0 settings reset\n"
           "      g battery level (85/15/7/USB full/none)  j charging on/off\n"
           "      v BLE Wi-Fi setup screen (or hold 3 s on Home's status area / anywhere on No Wi-Fi)\n");
}

static void inject_options(void)
{
    char b[768];
    snprintf(b, sizeof(b),
             "{\"t\":\"task\",\"seq\":%u,\"task\":{\"id\":\"t_opt\",\"env\":\"mac\",\"project\":\"demo-app\","
             "\"title\":\"Deploy preview build\",\"phase\":\"waiting_approval\",\"provider\":\"claude\","
             "\"model\":\"Model X\",\"started\":%lld,\"request\":{\"id\":\"r_opt%u\",\"kind\":\"approval\","
             "\"summary\":\"Run: make deploy-preview\",\"detail\":\"Builds the site and uploads it to the preview "
             "bucket. Directory: web\",\"blocking\":true,\"offer\":\"%032x\",\"options\":["
             "{\"id\":\"accept\",\"label\":\"Approve\"},{\"id\":\"decline\",\"label\":\"Deny\"}]}}}",
             s_seq++, (long long)sim_now() - 40, s_nid, s_nid);
    send_frame(b);
    snprintf(b, sizeof(b),
             "{\"t\":\"notify\",\"id\":\"n_sim%u\",\"task\":\"t_opt\",\"level\":\"attention\","
             "\"kind\":\"needs_approval\",\"title\":\"demo-app\",\"text\":\"Run command: make deploy-preview\"}",
             s_nid);
    s_nid++;
    send_frame(b);
}

static void answer(bool ok)
{
    char b[256];
    const pa_task_t *t = NULL;
    const pa_model_t *m = pebble_app_debug_model();
    for (int i = 0; i < m->n_tasks; i++) {
        if (strcmp(m->tasks[i].id, "t_opt") == 0) {
            t = &m->tasks[i];
        }
    }
    if (!t || !t->req_id[0]) {
        printf("[sim] no pending t_opt request (press o)\n");
        return;
    }
    if (ok) {
        snprintf(b, sizeof(b), "{\"t\":\"respond.result\",\"request\":\"%s\",\"ok\":true}", t->req_id);
        send_frame(b);
        transition_first(0, "running");
    } else {
        snprintf(b, sizeof(b), "{\"t\":\"respond.result\",\"request\":\"%s\",\"ok\":false,\"error\":\"Request expired\"}",
                 t->req_id);
        send_frame(b);
    }
}

static void quiet_now(void)
{
    const pa_model_t *m = pebble_app_debug_model();
    int64_t now = m->synced ? sim_now() : (int64_t)time(NULL);
    int off = m->have_offset ? m->utc_offset_min : 0;
    int mnt = (int)((((now + off * 60) % 86400) + 86400) % 86400 / 60);
    char b[160];
    snprintf(b, sizeof(b), "{\"t\":\"settings\",\"values\":{\"quiet_start\":%d,\"quiet_end\":%d}}", mnt,
             (mnt + 60) % 1440);
    send_frame(b);
}

static int s_ota = -1;

static void handle_key(SDL_Keycode k)
{
    switch (k) {
    case SDLK_1: inject_notify("info", "completed", "demo-app", "Write fixture tests"); break;
    case SDLK_2: inject_notify("attention", "needs_approval", "demo-app", "Approve command: make test"); break;
    case SDLK_3: inject_notify("error", "failed", "demo-app", "Build failed: 3 errors"); break;
    case SDLK_4: inject_notify("attention", "needs_input", "demo-app", "Which branch should I use?"); break;
    case SDLK_5: inject_notify("info", "info", "bridge", "Codex quota refreshed"); break;
    case SDLK_a: inject_task("running", (rand() & 1) ? "claude" : "codex"); break;
    case SDLK_c: transition_first(1, "completed"); break;
    case SDLK_f: transition_first(1, "failed"); break;
    case SDLK_p: transition_first(1, "waiting_approval"); break;
    case SDLK_r: transition_first(0, "running"); break;
    case SDLK_w: pebble_app_on_connection(PEBBLE_CONN_NO_WIFI, NULL); break;
    case SDLK_s: pebble_app_on_connection(PEBBLE_CONN_SEARCHING, NULL); break;
    case SDLK_x: pebble_app_on_connection(PEBBLE_CONN_AUTH_FAILED, NULL); break;
    case SDLK_k: pebble_app_on_connection(PEBBLE_CONN_CONNECTED, NULL); break;
    case SDLK_u:
        s_ota = 0;
        pebble_app_on_connection(PEBBLE_CONN_UPDATING, NULL);
        break;
    case SDLK_b: pebble_app_on_button(); break;
    case SDLK_LEFT: pebble_app_debug_show_page(0); break;
    case SDLK_RIGHT: pebble_app_debug_show_page(1); break;
    case SDLK_RETURN: pebble_app_debug_dismiss(); break;
    case SDLK_h: help(); break;
    case SDLK_o: inject_options(); break;
    case SDLK_y: answer(true); break;
    case SDLK_n: answer(false); break;
    case SDLK_m: pebble_app_on_wake(PEBBLE_WAKE_PICKUP); break;
    case SDLK_g: { /* battery: 85 -> 15 -> 7 -> 100 on USB -> no battery -> 85 */
        static int step;
        static const int levels[] = {85, 15, 7, 100, -2};
        step = (step + 1) % 5;
        int v = levels[step];
        hal_sim_set_has_battery(v != -2);
        hal_sim_set_power(v < 0 ? -1 : v, false, v == 100);
        pebble_app_debug_poll_power();
        printf("[sim] battery %s\n", v == -2 ? "none" : v == 100 ? "100% on USB" : "set");
        break;
    }
    case SDLK_j: {
        pebble_power_t p = hal_sim_get_power();
        hal_sim_set_power(p.percent, !p.charging, !p.charging);
        pebble_app_debug_poll_power();
        break;
    }
    case SDLK_v: pebble_app_on_connection(PEBBLE_CONN_PROVISIONING, HAL_SIM_PROV_DETAIL); break;
    case SDLK_e: send_frame("{\"t\":\"settings\",\"values\":{\"ambient\":true,\"dim_s\":5,\"off_s\":120}}"); break;
    case SDLK_z: quiet_now(); break;
    case SDLK_0:
        send_frame("{\"t\":\"settings\",\"values\":{\"ambient\":false,\"dim_s\":300,\"off_s\":1800,"
                   "\"quiet_start\":0,\"quiet_end\":0}}");
        break;
    case SDLK_q: exit(0);
    default: break;
    }
}

static lv_obj_t *s_dim;

static void make_mask(const sim_board_t *b)
{
    lv_obj_t *sys = lv_layer_sys();
    if (b->shape == PEBBLE_SHAPE_ROUND) {
        /* A thick grey ring outside the panel circle shows what the round glass clips. */
        int32_t d = b->w < b->h ? b->w : b->h;
        int32_t bw = d / 2; /* covers the square's corners (needs > 0.414 r) */
        lv_obj_t *m = lv_obj_create(sys);
        lv_obj_remove_style_all(m);
        lv_obj_set_size(m, d + 2 * bw, d + 2 * bw);
        lv_obj_center(m);
        lv_obj_set_style_radius(m, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(m, bw, 0);
        lv_obj_set_style_border_color(m, lv_color_hex(0x222222), 0);
        lv_obj_set_style_border_opa(m, LV_OPA_COVER, 0);
        lv_obj_remove_flag(m, LV_OBJ_FLAG_CLICKABLE);
    }
    s_dim = lv_obj_create(sys);
    lv_obj_remove_style_all(s_dim);
    lv_obj_set_size(s_dim, b->w, b->h);
    lv_obj_set_style_bg_color(s_dim, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_dim, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(s_dim, LV_OBJ_FLAG_CLICKABLE);
}

static void update_dim(void)
{
    static int last = -1;
    int br = hal_sim_brightness();
    if (br == last) {
        return;
    }
    last = br;
    /* Visualise panel brightness: 100 → clear, 0 → black. */
    lv_obj_set_style_bg_opa(s_dim, (lv_opa_t)(br >= 100 ? 0 : 255 - br * 255 / 100), 0);
}

static void read_stdin(void)
{
    static char buf[64 * 1024];
    static size_t len;
    struct pollfd p = {.fd = 0, .events = POLLIN};
    while (poll(&p, 1, 0) > 0 && (p.revents & POLLIN)) {
        ssize_t r = read(0, buf + len, sizeof(buf) - 1 - len);
        if (r <= 0) {
            return;
        }
        len += (size_t)r;
        char *nl;
        while ((nl = memchr(buf, '\n', len)) != NULL) {
            size_t l = (size_t)(nl - buf);
            if (l) {
                pebble_app_on_message(buf, l);
            }
            memmove(buf, nl + 1, len - l - 1);
            len -= l + 1;
        }
        if (len == sizeof(buf) - 1) {
            len = 0; /* oversized line: drop */
        }
    }
}

static void log_cb(lv_log_level_t level, const char *buf)
{
    (void)level;
    fputs(buf, stderr);
}

int main(int argc, char **argv)
{
    const char *scen_path = NULL, *board_name = "round466";
    float zoom = 1.0f;
    bool loop = false, use_stdin = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--scenario") == 0 && i + 1 < argc) {
            scen_path = argv[++i];
        } else if (strcmp(argv[i], "--board") == 0 && i + 1 < argc) {
            board_name = argv[++i];
        } else if (strcmp(argv[i], "--zoom") == 0 && i + 1 < argc) {
            zoom = (float)atof(argv[++i]);
        } else if (strcmp(argv[i], "--loop") == 0) {
            loop = true;
        } else if (strcmp(argv[i], "--stdin") == 0) {
            use_stdin = true;
        } else {
            fprintf(stderr, "usage: pebble_sim [--scenario F.jsonl] [--board round466|rect320x240] [--zoom 2]"
                            " [--loop] [--stdin]\n");
            return 2;
        }
    }
    const sim_board_t *b = sim_board_find(board_name);
    if (!b) {
        fprintf(stderr, "unknown board %s\n", board_name);
        return 2;
    }

    lv_init();
    lv_log_register_print_cb(log_cb);
    const pebble_hal_t *hal = hal_sim_init(b, false, false);
    lv_display_t *disp = lv_sdl_window_create(b->w, b->h);
    if (zoom > 0.1f && zoom != 1.0f) {
        lv_sdl_window_set_zoom(disp, zoom);
    }
    lv_sdl_window_set_title(disp, "AgentPebble simulator");
    lv_sdl_mouse_create();
    SDL_AddEventWatch(key_watch, NULL);

    pebble_app_init(disp, hal);
    make_mask(b);

    scenario_t sc = {0};
    bool have_sc = scen_path && scenario_load(&sc, scen_path);
    uint32_t t0 = lv_tick_get();
    if (have_sc) {
        scenario_start(&sc);
    } else {
        pebble_app_on_connection(PEBBLE_CONN_CONNECTED, NULL);
    }
    help();

    for (;;) {
        static uint32_t prov_at;
        if (hal_sim_take_prov_request()) {
            prov_at = SDL_GetTicks() + 1500; /* the device would reboot into provisioning */
        }
        if (prov_at && SDL_GetTicks() >= prov_at) {
            prov_at = 0;
            pebble_app_on_connection(PEBBLE_CONN_PROVISIONING, HAL_SIM_PROV_DETAIL);
        }
        uint32_t idle = lv_timer_handler();
        uint32_t now = lv_tick_get();
        if (have_sc) {
            scenario_step(&sc, now - t0);
            if (loop && scenario_done(&sc) && now - t0 > scenario_duration(&sc) + 8000) {
                t0 = now;
                scenario_start(&sc);
            }
        }
        while (s_nkeys > 0) {
            SDL_Keycode k = s_keys[0];
            memmove(s_keys, s_keys + 1, (size_t)(--s_nkeys) * sizeof(s_keys[0]));
            handle_key(k);
        }
        if (s_ota >= 0) {
            static uint32_t last;
            if (now - last > 60) {
                last = now;
                pebble_app_on_ota_progress((uint8_t)s_ota);
                if (++s_ota > 100) {
                    s_ota = -1;
                    pebble_app_on_connection(PEBBLE_CONN_CONNECTED, NULL);
                }
            }
        }
        if (use_stdin) {
            read_stdin();
        }
        update_dim();
        usleep((idle > 5 ? 5 : idle) * 1000);
    }
    return 0;
}
