# AgentPebble simulator

Runs the real app core (`firmware/components/pebble_app`) with the shared `firmware/config/lv_conf.h`
on the desktop. LVGL v9.5.0 and cJSON v1.7.19 are fetched at pinned tags into `sim/build/_deps`.
SDL2 comes from the system (`brew install sdl2 cmake ninja`).

```sh
cmake -S sim -B sim/build -G Ninja && cmake --build sim/build
ctest --test-dir sim/build              # model + fuzz (also under ASan/UBSan), app behaviour, fixtures, golden screenshots
```

## Interactive: `pebble_sim`

```sh
sim/build/pebble_sim --scenario protocol/fixtures/busy.jsonl [--board round466|rect320x240] [--zoom 2] [--loop]
some-bridge-mock | sim/build/pebble_sim --stdin           # one JSON frame per line on stdin
```

The mouse acts as touch: swipe horizontally between Home, Tasks and Quotas, tap a task for detail,
tap a notification to dismiss it. Frames the device sends (`hello`, `pong`, `ack`, `focus`, `status`)
are printed as `[tx] …`. HAL calls are printed as `[hal] …`. The grey ring shows what the round glass
clips, and a black overlay mimics panel brightness, so idle dimming is visible.

Keys: `1` completed, `2` approval, `3` failed, `4` question, `5` info toast. `a` adds a running task,
`c`/`f`/`p` completes, fails or blocks one, `r` resumes one. `w`/`s`/`x`/`k` set no Wi-Fi, searching,
auth failed or connected, and `u` simulates an OTA. `b` is the hardware button, left/right change
page, enter dismisses, `h` prints help.

v1.1: `o` adds an approval with options (hold a button for 1.2 s; the `respond` frame is printed),
then `y`/`n` answers it with `respond.result` ok / "Request expired". `m` is an IMU pick-up wake,
`e` turns ambient on (dim after 5 s), `z` starts a one-hour quiet window now, `0` resets those
settings. `v` shows the BLE Wi-Fi setup screen; holding 3 s on Home's status area (or anywhere on
"No Wi-Fi", `w`) opens the setup sheet. The sim HAL keeps `kv_set` values in memory (printed as
`[hal] kv …`). `g` cycles the battery (85 %, 15 %, 7 %, full on USB, no battery) and `j` toggles
charging; the app re-reads it at once.

## Headless: `pebble_shot`

A fake clock drives LVGL ticks and the app's uptime, so a scenario at time *t* renders the same pixels
every time (about 50 ms per shot).

```sh
sim/build/pebble_shot --scenario protocol/fixtures/attention.jsonl --t 4000 --out /tmp/a.png \
    [--board rect320x240] [--page 1] [--detail first|<task id>] [--dismiss] [--button]
sim/build/pebble_shot --shots sim/shots.txt --sheet sim/build/shots/sheet.png   # render all + contact sheet
sim/build/pebble_shot --shots sim/shots.txt --check     # what ctest runs
sim/build/pebble_shot --shots sim/shots.txt --update    # re-baseline sim/ref/ (explain why in the PR)
sim/build/pebble_shot --lint-fixtures protocol/fixtures
sim/build/pebble_shot --shots sim/shots.txt --only home_busy --bench 3000 --partial   # perf census
```

`shots.txt` options after `name board fixture t_ms`: `page=N`, `detail=ID|first`, `dismiss`, `button`,
`act=MS` (when actions happen; default `t_ms - 700`), `hold=OPT:MS[@AT]` (press button OPT of the
visible Wi-Fi setup sheet, card or detail for MS through a scripted touch pointer, at act time or at
AT; the voice card's buttons first), `press=X,Y:MS` (a raw touch), `mic=0|1:MS` (hold the Home / detail mic
button), `kid=N` (tap subagent row N), `wake` (IMU pick-up). Every shot
boots with an empty kv store and the default battery (87 %, on battery); `batt=85|15|40c|100u|none|unknown`
sets it before boot (`c` charging, `u` on USB). The sim HAL implements `start_provisioning`: about 0.4 s later
(`pebble_shot`) or 1.5 s later (`pebble_sim`) it reports `provisioning` with
`PROV_pebble-sim 246810`, as if the device had rebooted into setup. Voice: `mic_capture` fakes a 220 Hz sine and
`mic_level` a 3 Hz syllable-like swell; `audio_stream` calls are counted (`hal_sim_audio_*`).

`--bench MS` keeps running for MS more simulated milliseconds and reports:
- redrawn pixels per frame, to catch full-screen redraws;
- CPU time per frame;
- a census of draw tasks by type, including tasks whose bounding box is much larger than their clip
  (big shapes redrawn for a sliver).

`--partial` uses device-like 48-line partial buffers. With `PEBBLE_CENSUS_LABELS=1` the bench also
prints every label it redraws (find what invalidates a static screen); `PEBBLE_CENSUS_DEBUG=1` names
objects with oversized draw tasks.

Bench (`--bench 3000 --partial`, sim fake clock; device fps is bounded by the panel, see the
pebble_app README):

| Shot | Frames/s | Redrawn per frame |
|---|---|---|
| `ambient` (900 ms, before the wake) | 4.4 | 100 px (0.0 %) |
| `rect_ambient` (900 ms) | 4.4 | 64 px (0.1 %) |
| `detail_subagents` (comet) | 29.7 | 1.0 k (0.4 %) |
| `detail_busy` | 29.3 | 0.9 k (0.4 %) |
| `respond_hold` (ring filling) | 50 | 1.4 k (0.6 %) |
| `respond_pending` (spinner, then the result) | 23.3 | 12.6 k (5.8 %) |
| `detail_options`, `notify_options` (idle) | ~0 | nothing between events |
| `rect_home_busy` | 29 | 7.9 k (10.2 %) |
| `rect_detail_subagents` | 29.7 | 0.5 k (0.6 %) |
| `home_busy` (unchanged path) | 29 | 25 k (11.6 %) |
| `batt_85`, `batt_charging`, `batt_none` (Home) | 29 | 25.2 k (11.6 %), identical to `home_busy` |
| `rect_batt_85` | 29 | 7.9 k (10.2 %), identical to `rect_home_busy` |
| `ambient_batt_low` (900 ms) | 4.4 | 100 px |
| `prov_screen` (QR + countdown) | 0.7 | 6.0 k (2.8 %), the countdown once a second |
| `rect_prov_screen` | 0.7 | 3.1 k (4.0 %) |
| `prov_sheet` (idle) | 0 | nothing |
| `prov_sheet_hold` (ring filling) | 67 | 0.7 k (0.3 %) |
| `prov_longpress` (finger ring over Home) | 35 | 12 k (5.5 %), Home's orb still animates under it |

Run these from the repo root. `sim/shots.txt` lists the golden shots, which are stored in
`sim/ref/<board>/<name>.png`. Renders go to `sim/build/shots/`, and failing comparisons also write a
`*.diff.png` with changed pixels in magenta. The tolerance is 24 per channel on 0.15 % of pixels, to
absorb float trig differences between compilers.

## Layout

| File | Role |
|---|---|
| `src/hal_sim.c` | `pebble_hal_t` for the desktop. `send` prints and records frames, the clock is real or fake, kv is in memory, sounds/haptics are counted, `crash_report` returns a scripted crash once |
| `src/scenario.c` | JSONL fixture replay (see `protocol/fixtures/README.md`) |
| `src/main_sdl.c` | `pebble_sim` |
| `src/main_shot.c`, `src/png_util.c` | `pebble_shot`, PNG I/O, compare and contact sheet |
| `tests/test_model.c` | protocol/model unit tests (incl. v1.1 decode/encode) and a deterministic mutation fuzzer over all fixtures |
| `tests/test_ui.c` | app behaviour on the real UI, headless: settings persistence, clock, quiet hours, ambient/off/wake, hold-to-confirm respond (round and rect), crash report, subagent navigation |
