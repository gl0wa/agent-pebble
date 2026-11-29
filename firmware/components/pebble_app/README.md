# pebble_app: the app core (model and UI)

This component holds the platform-independent protocol decoder, the state model and the LVGL UI. The
same sources build under ESP-IDF and in the simulator (`sim/`). It talks to the outside world only
through `include/pebble_app.h` and `include/pebble_hal.h`.

| File | Role |
|---|---|
| `pa_proto.c` | cJSON → model and device-frame encoders (`hello`, `pong`, `ack`, `focus`, `status`) |
| `pa_model.c` | Fixed-size state (24 tasks, 8 quotas × 4 windows, 8 envs, 6 queued notifications), clock sync, change mask, transitions |
| `pa_theme.c` | Palette, provider colours, layout profiles (round466, rect320x240), and text fallback for glyphs missing from the font |
| `pa_ui.c` | Tileview navigation, page dots, status pill, timers, dimming, burn-in shift |
| `pa_ui_home.c`, `pa_ui_tasks.c`, `pa_ui_detail.c`, `pa_ui_quotas.c`, `pa_ui_overlay.c` | Screens |
| `pa_config.h` | Tunables, overridable with `-D` or at runtime via `hal->kv_get` |

## Integration contract

- **Threading.** Call every `pebble_app_*` function from the LVGL task while holding the LVGL lock.
  The app creates two `lv_timer`s: ambient animation at 33 ms and housekeeping at 1 s. They run
  inside `lv_timer_handler()`. Copy incoming WebSocket frames and hand them to the LVGL task. The app
  never blocks, and `hal->send` is called from that task.
- **Connection.** Call `pebble_app_on_connection(PEBBLE_CONN_CONNECTED, …)` once the WebSocket is
  authenticated. The app then sends `hello`, using `kv_get("device_id")`, falling back to `"pebble"`.
  It answers `ping` with `pong`, sends `status` every 60 s with battery and RSSI from the HAL,
  and sends `ack` and `focus` frames. The firmware should not send these frames itself.
- **Brightness.** The app owns `hal->set_brightness`: `bright` (default 80) when active, `dim`
  (default 12) after 300 s idle, and 0 after 1800 s idle unless someone needs the user. Animations
  stop while the screen is dimmed or off. New attention or failure events and notifications wake it.
  Touch activity comes from LVGL's `lv_display_get_inactive_time()`, so touch must be registered as an
  LVGL input device.
- **Burn-in.** The whole UI shifts by up to ±3 px every 120 s.
- **Memory.** Static RAM is about 26 KB: `g_pa` is about 16 KB and the decode scratch about 10 KB, all
  in `.bss`. LVGL objects use roughly 300 small allocations, created once at init and reused
  (row and card pools). The UI never creates or deletes objects per frame. cJSON allocates per frame,
  bounded by the 16 KiB frame cap and a nesting limit of 12.
- **Fonts.** The UI uses Montserrat 14/16/20/24/28/32/48 from `lv_conf.h`. Text is filtered against the
  font, so accents become ASCII (é → e) and `…` becomes `...`. Emoji and CJK are dropped instead of
  being drawn as boxes. Adding a font with more glyphs makes them render automatically.

## Design

- **True black, one accent per state.** Running is blue, needs-you is amber, failed is red, done is
  green, limited is violet, and idle is a pale stone. A provider is shown as a colour plus a word,
  never a logo.
- **Home.** A pebble character with a radial-gradient body and eyes shows the overall state at a glance:
  - idle: it breathes slowly;
  - running: one satellite per running agent orbits on a tilted path and passes in front of the orb;
    the eyes follow the orbit;
  - needs you: it pulses amber and shows a count badge;
  - failure: it flashes red with "- -" eyes;
  - completion: it ripples green with happy eyes;
  - disconnected: it sleeps, with a rotating scan arc while searching.

  A big number and word give the state ("2 need you"). The next line shows the request summary or the
  task. The outer rings are quota session windows, one per provider: provider colour, turning amber
  at 75 % and red at 90 %.
- **Tasks.** People-needed tasks come first, with an amber edge bar. Subagents are indented under
  their parent. Rows fade out towards the top and bottom of the circle. Tapping a row opens the detail
  view and sends `focus`.
- **Detail.** A progress ring runs around the edge. It is determinate from `progress`, a circling comet
  while running, and pulsing while waiting. The view shows elapsed time, the request box and the child
  count. Tap, swipe or press the button to go back. This sends `focus:null`.
- **Notifications.** A full-screen card with an edge ring. Completed and info cards drain the ring as a
  countdown and auto-dismiss after 6 s. Attention and error cards pulse until tapped. Dismissing sends
  `ack`. Cards play cues through `play_sound` and `haptic`.
- **Animation cost.** Only small objects move (halo rings, satellites, eyes), so a frame redraws about
  a 200 × 200 px area. The orb gradient is redrawn under the halo. A pre-rendered orb image is a
  possible optimisation if profiling shows it matters.
