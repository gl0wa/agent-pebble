# pebble_app: the app core (model and UI)

This component holds the platform-independent protocol decoder, the state model and the LVGL UI. The
same sources build under ESP-IDF and in the simulator (`sim/`). It talks to the outside world only
through `include/pebble_app.h` and `include/pebble_hal.h`.

| File | Role |
|---|---|
| `pa_proto.c` | cJSON → model (protocol v1.1: `utc_offset`, `settings`, `request.options`, `respond.result`) and device-frame encoders (`hello`, `pong`, `ack`, `focus`, `status`, `respond`) |
| `pa_model.c` | Fixed-size state (24 tasks, 8 quotas × 4 windows, 8 envs, 6 queued notifications), clock sync, change mask, transitions |
| `pa_theme.c` | Palette, provider colours, layout profiles (round466, rect320x240), and text fallback for glyphs missing from the font |
| `pa_ui.c` | Tileview navigation, page dots, status pill (round) / header bar (rect), timers, power states (active, dim, ambient, off), quiet hours, burn-in shift |
| `pa_ui_home.c`, `pa_ui_tasks.c`, `pa_ui_detail.c`, `pa_ui_quotas.c`, `pa_ui_overlay.c` | Screens |
| `pa_ui_ambient.c` | Always-on ambient face |
| `pa_ui_respond.c` | Hold-to-confirm buttons and the respond status (detail, the notification card, and local actions such as Wi-Fi setup) |
| `pa_ui_batt.c` | Battery indicator (Home clock row / rect header on Home / ambient low-battery cell) and the `get_power` poll |
| `pa_ui_prov.c` | BLE Wi-Fi setup: the long-press to start it, its confirm sheet, and the QR/PIN screen |
| `pa_ui_voice.c` | Push-to-talk voice (v1.2): mic buttons, recording view, transcript card, confirm, reply and TTS |
| `pa_config.h` | Tunables, overridable with `-D` or at runtime via `hal->kv_get` (see the key table below) |
| `pa_debug.c` | Touch events as `log` frames (always on, at most 4/s). With `-DPEBBLE_APP_DEBUG_FRAMES`: a dev-only `{"t":"_dbg","mask":N}` frame for remote navigation plus an invalidation report |

## Integration contract

- **Threading.** Call every `pebble_app_*` function from the LVGL task while holding the LVGL lock.
  The app creates two `lv_timer`s: ambient animation at 33 ms and housekeeping at 1 s. They run
  inside `lv_timer_handler()`. Copy incoming WebSocket frames and hand them to the LVGL task. The app
  never blocks, and `hal->send` is called from that task. A network task that spins at a priority
  above the LVGL task starves rendering (seen as 2–7 s frames), so block on events instead.
- **New source files.** The component globs `src/*.c` without `CONFIGURE_DEPENDS`, so run
  `idf.py reconfigure` after adding a file.
- **Connection.** Call `pebble_app_on_connection(PEBBLE_CONN_CONNECTED, …)` once the WebSocket is
  authenticated. The app then sends `hello`, using `kv_get("device_id")`, falling back to `"pebble"`.
  It answers `ping` with `pong`, sends `status` every 60 s with battery and RSSI from the HAL,
  and sends `ack` and `focus` frames. The firmware should not send these frames itself.
- **Crash report.** Right after `hello`, the app sends the string `hal->crash_report()` returns, verbatim
  (it must be a complete `crash` frame). It asks once per connect; return it only once per boot.
- **Brightness and power.** The app owns `hal->set_brightness`. States:
  - *active*: `brightness` (default 80);
  - after `dim_s` idle (default 300): *dim* (`dim`, default 12), or the *ambient* face at the same
    level when `ambient` is on;
  - after `off_s` idle (default 1800): *off* (0), unless someone needs the user;
  - during quiet hours every state is capped at `quiet_bright` (default 20).

  Animations stop while dim or off; ambient runs only its slow breathing. Touch activity comes from
  LVGL's `lv_display_get_inactive_time()`, so touch must be registered as an LVGL input device.
  After an automatic screen timeout the full UI can be woken by touch, the button, new attention or failure
  events, a shown notification, and `pebble_app_on_wake(PEBBLE_WAKE_PICKUP)` from the IMU (ignored when
  the `pickup_wake` setting is off). Tap BOOT to lock or wake on Waveshare.
  Battery operation caps brightness at 35% and enabled dim/off delays at 20/60 seconds.
- **Sound.** Cues go through `hal->play_sound` and `hal->haptic`, never during quiet hours or when
  `sound` is off (haptics also follow the local `haptic` key). `hal->set_volume` (optional) receives
  `volume`, or 0 when `sound` is off, at boot and on every settings change. Hold-to-confirm uses a
  short haptic tick, or `PEBBLE_SOUND_TICK` on boards without haptics.

## Battery

- **Data:** `hal->get_power()` (optional), polled every 30 s (`PEBBLE_CFG_POWER_POLL_S`) by the 1 Hz
  housekeeping timer, and once at init; the widgets are rebound only when the reading changes. The
  `status` frame reuses the same reading. Hidden entirely without `info.has_battery`, without
  `get_power`, or while `percent` is -1.
- **Look:** an outlined cell with a level fill, then the percentage. Neutral grey normally, amber
  below 20 %, red below 10 %; a green bolt and a green fill while charging; "Full" in green on USB at
  100 %.
- **Where:** round Home: in the clock row at 12 o'clock (`[moon] 08:06 [battery]`, centred as a
  group), inside the Wi-Fi setup long-press zone, which keeps working (the battery is not
  clickable). Rect: in the header after the clock, on Home only; it drops its percentage, then
  itself, if a centred title would collide. Ambient: only a tiny dim-red cell, when below 15 %
  (`PEBBLE_CFG_AMBIENT_LOW_BATT`) and not charging or on USB.
- **Cost:** no animation; nothing redraws unless the reading changes (bench unchanged).

## Wi-Fi setup over Bluetooth

See `docs/provisioning.md`, "BLE provisioning".

- **Starting it** needs `hal->start_provisioning` (without it the gesture does nothing). Hold 3 s on
  Home's status area (round: the clock / hosts line at the top; rect: the right half of the header,
  Home page only), or anywhere on Home while it shows "No Wi-Fi", where a blue hint says so. A ring
  fills at the finger from 0.5 s; moving more than 18 px, lifting early or a swipe cancels. Then a
  confirm sheet opens ("Set up Wi-Fi?") whose only action is a hold-to-confirm Start button (the
  respond widget, 1.2 s). Tapping elsewhere or "Cancel" closes it, as do 30 s without a decision.
  Only then does the app call `hal->start_provisioning()` and show "Starting Bluetooth setup...".
- **While `PEBBLE_CONN_PROVISIONING`** (detail `"<adv name> <PIN>"`): a full screen (rect: under the
  header) with a QR code for the Espressif ESP BLE Provisioning app
  (`{"ver":"v1","name":"…","pop":"…","transport":"ble"}`), the PIN grouped as `123 456`, the device
  name, "Open ESP BLE Provisioning app > scan", and a countdown from 10:00 (from when the state was
  entered). The screen never dims or turns off meanwhile and Home stops animating under it. A
  detail without a numeric PIN shows the name and no QR.
- **Cost:** the QR is an LVGL I1 canvas (`LV_USE_QRCODE` in `lv_conf.h`), rendered once per
  session: about 4.2 KB of heap at 180 px (round) and 2.3 KB at 136 px (rect), plus two
  short-lived buffers of about 0.2 KB while encoding. Flash: qrcodegen 6.4 KB + lv_qrcode 1.4 KB +
  `pa_ui_prov.c` 4.0 KB. Only the countdown redraws, once a second.

## Voice (protocol v1.2)

See `docs/protocol.md`, "Voice". Everything is hidden unless the bridge's `hello` carries `voice` (with `stt`),
the HAL has `mic_capture`, and the device is connected.

- **Speak controls.** Home uses a lower-center waveform pill (rect: top right), mode `auto` without a task (the bridge
  picks `status` or `new`); shown when `actions` has `status` or `new`. Task detail: in the content column just
  above the subagents, mode `auto` with the task (`reply` or `answer`); shown when `actions` has `reply` or
  `answer`, and hidden while the request has answer buttons.
- **One press.** `pebble_app_on_speak()` starts hands-free capture. Pause or press again to finish,
  or tap the center disc to cancel. The existing voice session still handles confirmations.
- **Push-to-talk.** Press and hold: `voice.start` (`id` `v_<n>`), `hal->mic_capture(true)`, a full-screen view with
  a VU ring and halo from `hal->mic_level` (33 ms), a timer (amber in the last 5 s) and "Release to send / Slide
  away to cancel". Release: `mic_capture(false)` then `voice.end`. Sliding more than 110 px (rect 70 px) from the
  press turns the view grey ("Release to cancel"); releasing there sends `voice.cancel`. A press shorter than
  350 ms is cancelled with "Hold to talk". At 30 s the recording ends by itself. `pebble_app_on_ptt()` does the
  same for a hardware button (and `POST /debug/ptt`).
- **Card.** "Transcribing..." until `voice.transcript` for this session id (others are ignored; 15 s: "No answer
  from bridge" and `voice.cancel`). The card shows an intent chip, what will happen ("Reply to <title>",
  "Answer question · <title>", "New task in <project>" with up to 6 project chips, the first preselected), the
  transcript in quotes, and one hold-to-confirm button per action (the `pa_ui_respond` widget in local mode,
  1.2 s). Confirming sends `voice.confirm` (with `project` for `new`), then shows `voice.result`: a check that
  closes after 2.5 s, or the error. "Cancel" sends `voice.cancel`; an idle card cancels itself after 60 s.
- **Status.** `intent:"status"` (or no actions) shows "Checking..." until `voice.reply`, then the reply text (up to
  6 lines). `audio.start` calls `hal->audio_stream(true, rate)` unless quiet hours are on, `sound` is off or
  `volume` is 0 (text only), and `audio.end` calls `audio_stream(false, 0)`. Closing the card stops the audio
  with `audio_stream(false, 1)`. The reply closes on a tap or 20 s after the speech ends.
- The screen never dims during a session, and Home stops animating under it.
- **Cost:** about 2.4 KB of static RAM (`pa_voice_rx_t` in the model, `pa_voice_t`) and roughly 60 LVGL objects
  created once. While recording, a frame redraws about 29 % of the round screen (VU ring and halo); cards are
  static.

## Settings and kv keys

All values are decimal strings in `hal->kv_set`/`kv_get`; booleans are `0`/`1`. The app writes a key
only when its value changes (flash wear). Bridge-controlled keys come from the v1.1 `settings` frame
(a partial update), are persisted, and are read back at `pebble_app_init`.

| Key | Range / default | Source | Meaning |
|---|---|---|---|
| `sound` | 0/1, 1 | bridge | Cues on/off |
| `volume` | 0..100, 60 | bridge | Passed to `hal->set_volume` |
| `quiet_start`, `quiet_end` | 0..1439, 0/0 | bridge | Local minutes; may wrap midnight; equal = no quiet hours |
| `brightness` | 1..100, 80 | bridge | Active brightness. Replaces the M1 key `bright`, still read as a fallback |
| `dim_s` | 0..65535, 300 | bridge | Idle seconds before dim/ambient, 0 = never |
| `off_s` | 0..65535, 1800 | bridge | Idle seconds before off, 0 = never |
| `ambient` | 0/1, 0 | bridge | Ambient face instead of dim |
| `pickup_wake` | 0/1, 1 | bridge | Honour `pebble_app_on_wake(PEBBLE_WAKE_PICKUP)` |
| `utc_offset` | -840..840 | app | Last host UTC offset (minutes), so the clock works before the bridge reconnects |
| `dim` | 0..100, 12 | local | Dim/ambient brightness |
| `quiet_bright` | 1..100, 20 | local | Brightness cap during quiet hours |
| `haptic` | 0/1, 1 | local | Haptics on/off |
| `shift_s`, `shift_px` | 120, 3 | local | Burn-in shift period and amplitude (full UI) |
| `toast_ms` | 1000..60000, 6000 | local | Auto-dismiss of info/completed cards |
| `device_id` | string | firmware | Sent in `hello` (falls back to `pebble`) |

Compile-time defaults are the `PEBBLE_CFG_*` macros in `pa_config.h`.
- **Burn-in.** The whole UI shifts by up to ±3 px every 120 s. The ambient face roams ±10 px, one step a minute.
- **Memory.** Static RAM is about 36 KB: `g_pa` (model with request options, two respond panels,
  detail pools) is about 22 KB and the decode scratch about 14 KB, all in `.bss`. Canvases in the
  LVGL heap (PSRAM on the device) take about 434 KB for the full-screen round bezel (none on rect)
  plus about 54 KB per orb mood that has been shown. LVGL objects use roughly 300 small allocations, created once at init and reused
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
- **Clock.** Local time from `now` + `utc_offset` (24 h), small at 12 o'clock on round Home and in
  the rect header. Hidden until both are known (a v1 bridge sends no offset). A moon glyph next to it
  marks quiet hours.
- **Detail.** A progress ring runs around the edge (rect: a small ring with the elapsed time inside).
  It is determinate from `progress`, a circling comet while running, and full while waiting. The view
  shows elapsed time, the request box and the subagent tree: one row per child (phase dot, title,
  `done/total` with a thin bar, else elapsed or phase), "N SUBAGENTS" above them (the reported
  `children` count if larger, with "+k not listed"). On round, the main block is centred and the rows
  hang below it; scroll up to reach them. Tapping a row opens that child (it shows "^ parent" on
  top); tap the background or swipe sideways to go back one level. Each change
  sends `focus`; leaving sends `focus:null`.
- **Responding (v1.1).** When `request.options` is present, detail and the attention card show one
  round button per option (≤ 2: a row; 3: a row; 4: a 2 × 2 grid on round). The icon and colour come
  from the id/label (accept/approve: green check; decline/deny/cancel: red cross; "session"/"always"
  variants: loop; anything else: its number). Pressing starts filling the ring; the haptic ticks;
  after 1.2 s of continuous pressing the app sends `respond` and shows a spinner. Releasing or sliding
  off before that cancels; a tap does nothing. Buttons do not bubble taps or chain scrolls/swipes.
  `respond.result` ok shows a green check (the card then dismisses itself after 1.6 s); an error
  shows its text and re-enables the buttons. No answer in 15 s counts as an error ("No answer from
  bridge"); not connected fails immediately. Without `options` the request stays read-only:
  "Respond on your computer".
- **Quiet hours.** No sounds or haptics; brightness capped; info/completed toasts are acked silently
  and never shown or woken for; attention and error cards still show.
- **Ambient.** True black, a thin grey clock, and three tiny glyphs: attention count (amber dot,
  breathing 4 s), running count (blue), worst quota % (amber/red when high), "offline" when
  disconnected, a moon in quiet hours. The face moves 1 px a minute on a 10 px orbit. Touch on the
  ambient face only wakes (it does not click through).
- **Rect profile (320 × 240).** Same code, layout profile `!L->round`: a header bar (clock, moon,
  page/context title, host status), Home as compact orb + headline, three task rows and per-provider
  quota bars; notification as a framed card under the header; detail as a scroll list with a hero
  row. During a respondable detail the header reads "HOLD TO ANSWER".
- **Notifications.** A full-screen card with an edge ring. Completed and info cards drain the ring as a
  countdown and auto-dismiss after 6 s. Attention and error cards pulse until tapped. Dismissing sends
  `ack`. Cards play cues through `play_sound` and `haptic`.
- **Redraw hygiene.** `pa_label_set`, `pa_text_color`, `pa_bg_color` and `pa_show` skip no-op writes
  (LVGL invalidates on every style write; DOTS-mode labels rewrite their own text, so label changes
  are detected with a hash kept in `user_data`). Home is not refreshed while covered by detail or a
  card. Static screens (detail or a card with answer buttons) redraw nothing between events.
- **Animation cost.** On the device, the animated screens run at about 31 fps and 13–14 ms per frame.
  Only small objects move (halo opacity, satellites, eyes, the detail comet, the notification pulse),
  so a frame redraws about 13 % of the screen. Expensive shapes are pre-rendered into canvases: the
  quota bezel is an opaque RGB565 image, re-rendered only when quotas change, and the gradient orb has
  one ARGB8888 buffer per mood. Halos keep a fixed radius so the circle-mask cache stays warm. Home
  stops animating while it is covered by detail or a notification. Measure changes with
  `pebble_shot --bench`.
