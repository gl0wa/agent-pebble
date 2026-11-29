# Roadmap

## M0: Investigation ✅
Hardware identification, research into T3 Code integration and quotas, the Muse Gadget SDK and prior art. See `docs/research/`.

## M1: End-to-end prototype (current)
- [ ] **Firmware platform:**
  - [ ] ESP-IDF project, 32 MB partition table (factory + 2 × OTA + assets).
  - [ ] BSP-based board bring-up and LVGL glue.
  - [ ] Wi-Fi and USB-console provisioning.
  - [ ] mDNS and a WebSocket client to the bridge.
  - [ ] HTTP push OTA with rollback.
- [ ] **App core:** protocol decoding, state model, first UI (tasks, agents, quotas, notifications), animations.
- [ ] **Simulator:**
  - [ ] SDL window and headless PNG renderer.
  - [ ] Fixture replay.
  - [ ] Golden screenshots.
- [ ] **Bridge:**
  - [ ] T3 adapter (thread list and quotas), normaliser and notifications.
  - [ ] Device WebSocket server with mDNS.
  - [ ] Mock and replay mode, `provision` and `ota` commands.
- [ ] **E2E:** live T3 activity on the physical device. All later development happens over the air.

## M2: Daily driver
- [ ] Burn-in protection, ambient and idle mode, dimming, and IMU wake on pick-up.
- [ ] Sound and haptic cues, and quiet hours.
- [ ] Bridge as a launchd/systemd service, with multiple environments (Mac and devbox).
- [ ] Subagent tree and progress detail for the focused task.
- [ ] Remote log viewer, crash dumps over the bridge.

## M3: Interaction
- [ ] Answer approvals and questions from the device. This needs an operate credential and on-device confirmation.
- [ ] Voice: push-to-talk via the ES7210 microphone array and the ES8311 speaker.
- [ ] Propose upstream T3 Code changes: an `activity:read` scope, a local awareness stream, a `requests:respond` scope.

## M4: More hardware and orchestrators
- [ ] M5Stack CoreS3 SE and Core2: `board_*` components plus a 320×240 rectangular layout profile.
- [ ] Adapters for standalone Claude Code and Codex CLI, and others.
- [ ] BLE provisioning, signed release OTA from GitHub Releases, a web flasher.
