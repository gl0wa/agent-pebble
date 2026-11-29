# AGENTS.md

Instructions for AI coding agents (Claude Code, Codex, OpenCode, Cursor, Gemini, Copilot …) and humans.
This file is canonical. `CLAUDE.md` imports it, so do not duplicate rules elsewhere.

## Project

AgentPebble is an open-source (MIT) ambient companion device for AI coding agents. A host **bridge**
normalises orchestrator state (T3 Code first) into a small protocol. **Firmware** for an ESP32-S3 round
AMOLED renders it with LVGL, and a **desktop simulator** runs the same UI code.

Read first: `docs/architecture.md`, `docs/protocol.md`, `docs/roadmap.md`. Background: `docs/research/`.

## Layout

| Path | What | Stack |
|---|---|---|
| `bridge/` | Host daemon: orchestrator adapters, device WS server, provisioning and OTA CLI | TypeScript, Node ≥ 22 |
| `firmware/` | ESP-IDF project (`main/`, `components/board_*`, `components/pebble_app`) | C, ESP-IDF 5.5, LVGL 9.5 |
| `firmware/components/pebble_app` | Platform-independent app core: model and UI. Never include `esp_*`/SDL headers here. | C, LVGL |
| `firmware/config/lv_conf.h` | The single LVGL config shared by device and simulator | |
| `sim/` | Desktop simulator (SDL2 window or headless PNG) | C, CMake |
| `protocol/fixtures/` | Scenario streams (JSONL) shared by the simulator, bridge mock mode and tests | |

## Commands

```sh
# Simulator (fast UI loop, no hardware)
cmake -S sim -B sim/build -G Ninja && cmake --build sim/build
sim/build/pebble_sim --scenario protocol/fixtures/busy.jsonl     # interactive SDL window
ctest --test-dir sim/build                                       # model/fuzz tests, fixtures, golden screenshots
sim/build/pebble_shot --shots sim/shots.txt --sheet sim/build/shots/sheet.png   # render every golden shot
sim/build/pebble_shot --shots sim/shots.txt --update             # re-baseline sim/ref/ (explain why in the PR)

# Firmware (requires ESP-IDF 5.5: `. $IDF_PATH/export.sh`)
cd firmware && idf.py build
idf.py -p <port> flash monitor          # USB
../bridge/bin/pebble ota <host>         # wireless (after first USB flash)

# Bridge
cd bridge && npm install && npm test
npm run dev -- --mock ../protocol/fixtures/busy.jsonl
```

Each component's README documents its exact commands. Keep this section in sync when they change.

## Rules

- **Privacy (this repo is public).** Never commit or print secrets, tokens, Wi-Fi credentials, MAC addresses,
  serial numbers, usernames, home paths, emails, or real thread or project content. Fixtures use invented data.
  Local secrets live outside the repo or in gitignored files.
- **Devices:** only one agent at a time may use the serial port. Never burn eFuses (secure boot, flash
  encryption, anti-rollback), and never erase the flash without a backup.
- **Protocol changes:** update `docs/protocol.md` first, then the bridge and firmware in the same PR, plus fixtures.
- **UI changes:** check them in the simulator and update the golden screenshots deliberately (explain why in the PR).
- **Licensing:** original code is MIT. Code adapted from Apache-2.0 sources (e.g. the Muse Gadget SDK, esp-bsp) keeps
  its header and attribution in `THIRD_PARTY_NOTICES.md`. Use only original or openly licensed art and fonts.
- **Style:**
  - C follows ESP-IDF style (4 spaces, `snake_case`, a `pebble_` prefix in shared code).
  - TypeScript is strict, ESM, and checked by tsc/vitest.
  - Keep functions small, and write comments only for the non-obvious.
- **Branches and PRs:** never commit to `main` directly. Use `feat/…` or `fix/…` branches with focused PRs and a clear
  description of how the change was verified (simulator, unit tests, on-device).
