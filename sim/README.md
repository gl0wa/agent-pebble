# AgentPebble simulator

Runs the real app core (`firmware/components/pebble_app`) with the shared `firmware/config/lv_conf.h`
on the desktop. LVGL v9.5.0 and cJSON v1.7.19 are fetched at pinned tags into `sim/build/_deps`.
SDL2 comes from the system (`brew install sdl2 cmake ninja`).

```sh
cmake -S sim -B sim/build -G Ninja && cmake --build sim/build
ctest --test-dir sim/build              # model + fuzz (also under ASan/UBSan), fixtures, golden screenshots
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

`--bench MS` keeps running for MS more simulated milliseconds and reports:
- redrawn pixels per frame, to catch full-screen redraws;
- CPU time per frame;
- a census of draw tasks by type, including tasks whose bounding box is much larger than their clip
  (big shapes redrawn for a sliver).

`--partial` uses device-like 48-line partial buffers.

Run these from the repo root. `sim/shots.txt` lists the golden shots, which are stored in
`sim/ref/<board>/<name>.png`. Renders go to `sim/build/shots/`, and failing comparisons also write a
`*.diff.png` with changed pixels in magenta. The tolerance is 24 per channel on 0.15 % of pixels, to
absorb float trig differences between compilers.

## Layout

| File | Role |
|---|---|
| `src/hal_sim.c` | `pebble_hal_t` for the desktop. `send` prints the frame, and the clock is real or fake |
| `src/scenario.c` | JSONL fixture replay (see `protocol/fixtures/README.md`) |
| `src/main_sdl.c` | `pebble_sim` |
| `src/main_shot.c`, `src/png_util.c` | `pebble_shot`, PNG I/O, compare and contact sheet |
| `tests/test_model.c` | protocol/model unit tests and a deterministic mutation fuzzer over all fixtures |
