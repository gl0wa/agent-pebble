# Roadmap

## M0: Investigation ✅
We identified the hardware and researched four areas: T3 Code integration, quotas, the Muse Gadget SDK and prior art. See `docs/research/`.

## M1: End-to-end prototype ✅
- [x] **Firmware platform:**
  - [x] ESP-IDF project with a 32 MB partition table.
  - [x] Board bring-up and LVGL glue.
  - [x] USB console provisioning, Wi-Fi, mDNS and an authenticated WebSocket.
  - [x] HTTP push OTA with rollback.
- [x] **App core:** protocol decoding, state model, the round UI (home orb, tasks, detail, quotas, notifications) and
  31 fps on the device.
- [x] **Simulator:** SDL and headless PNG rendering, fixture replay, golden screenshots and fuzzed model tests.
- [x] **Bridge:** T3 adapter (threads, subagents, quotas), notifications, device server, mock mode, provisioning and OTA CLI.
- [x] **E2E:** live T3 activity shows on the physical device, and development now happens over the air.

## M2: Daily driver ✅ (some checks are on-device only)
- [x] Burn-in-safe ambient mode, dimming and panel sleep, plus a clock driven by the bridge's UTC offset.
- [x] IMU pick-up wake. *Firmware done; judging it with real handling still needs a person.*
- [x] Procedural sound cues and quiet hours. *A person still has to judge how the cues sound.*
- [x] PWR key (verified on device).
- [x] Bridge as a launchd/systemd user service.
- [x] Bridge config file with live device settings.
- [x] Multiple environments.
- [ ] Add the devbox environment. Needs: SSH host trust plus a read-only token issued there.
- [x] Subagent tree and progress in task detail.
- [x] Remote device logs, plus crash reports decoded with addr2line.

## M3: Interaction
- [x] Answer approvals and multiple-choice questions from the device. It is opt-in, uses a separate operate credential and
  requires hold-to-confirm.
  - [ ] Enable it for the user: needs the user's decision to issue an operate token.
- [ ] Voice: push-to-talk using the ES7210 mic array and the ES8311 speaker.
  - [x] Bridge pipeline for local transcription, status, confirmed replies and answers, and new T3 threads.
- [ ] Conversation modes (Brief, Debrief, Check-in, Catch-up, Plan, Chat) with a read-only companion: `docs/conversation-modes.md`.
- [x] Draft the upstream T3 Code proposals: `docs/upstream/t3code-proposals.md`.
  - [ ] File the proposals upstream.

## M4: More hardware and orchestrators
- [x] M5Stack CoreS3 SE and Core2 (v1.0 and v1.1) board ports with a 320×240 layout profile. *These are compile-only: the hardware hasn't been tested.*
- [x] Standalone Claude Code and Codex CLI adapters via hooks (`docs/adapters.md`).
  - [ ] Install the hooks on the user's machine: needs the user's OK, because it edits global agent settings.
- [x] BLE Wi-Fi provisioning, verified with `esp_prov`.
  - [ ] Provisioning screen with QR code and a long-press trigger.
  - [ ] `pebble provision --ble`.
- [x] CI, tagged releases with merged images, an ESP Web Tools flasher and a Pages workflow.
  - [ ] Enable GitHub Pages and cut the first release.
- [ ] Signed release OTA from GitHub Releases. The design is in `docs/release.md`.
