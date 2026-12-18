# Architecture

```
 T3 Code server (Mac)   ─┐  WebSocket RPC (orchestrationProtocol=2), read-only bearer token
 T3 Code server (devbox) ┼──►  bridge/  (TypeScript, Node ≥ 22, runs on the host)
 other orchestrators     ┘       • adapters/  T3, replay, Claude Code, Codex CLI, Muse Code
                                 • normaliser: phase, attention, notifications, quotas
                                 • device server: WSS :8787 /device, mDNS _agentpebble._tcp
                                 • tools: USB provisioning, OTA push, log viewer
                                        │  docs/protocol.md (small JSON frames)
                                        ▼
            firmware/ (ESP-IDF 5.5 + LVGL 9.5, C)              sim/ (desktop, SDL2 or headless PNG)
              main/              Wi-Fi, WS client, OTA, console      same pebble_app + LVGL + lv_conf.h,
              components/pebble_app   platform-independent core ◄──── hal_sim.c, fixture replay
              components/board_*      pebble_hal_t per board
```

## Connection and interaction model

One enrolled bridge aggregates multiple environments. Keep orchestrator credentials, optional
speech processing and action dispatch there. A touch or voice action belongs to a current task and
session. Read-only adapters can supply activity without gaining control of another source.
[Adapter capabilities](adapters.md) · [Roaming setup](roaming.md)

The station owns network selection. The WebSocket manager owns discovery and authentication.
An IP change invalidates the socket, while an unavailable agent or bridge leaves healthy Wi-Fi alone.
Discovery uses IPv4 hints and an optional routed endpoint for the same identity. A fresh snapshot
re-enables interaction. Previous activity stays in RAM with a last-known label during an outage.

## Decisions (and why)

| Decision | Rationale | Research |
|---|---|---|
| A host **bridge** sits between the orchestrators and the device. | By default T3 binds only to 127.0.0.1. The smallest T3 scope (`orchestration:read`) can still read every transcript, so it must not live on a device that can be stolen. A T3 snapshot is hundreds of KB, and its schema changes weekly. The bridge also lets several environments and orchestrators feed one device. | [t3code-integration](research/t3code-integration.md) |
| Reuse T3's own streams (`subscribeShell`, `subscribeServerConfig`) and its phase/attention logic. | T3 already computes thread phase, pending approvals and questions, the subagent lineage, and quota windows, including Claude and Codex probes. We don't re-derive any of it. | same |
| **ESP-IDF 5.5 + LVGL 9.5, in C**. | It is the vendor stack for the Waveshare board, CoreS3 and Core2. It gives the best rendering performance, plus native OTA, rollback and signing, and the same UI code compiles into the simulator. | [hardware](research/hardware.md) |
| **pebble_app** is platform-independent behind a tiny `pebble_hal_t`. | One UI codebase serves both the device and the simulator, and later boards only add a `board_*` component and a layout profile (round vs rect). | hardware §6 |
| **Desktop simulator** with headless PNG rendering. | Agents and CI can iterate on the UI in seconds and run golden-screenshot tests without hardware. | hardware §4 |
| The device is a WebSocket **client**; the bridge is the server, found by mDNS. | The device holds no orchestrator credentials. A single bridge can serve several devices. | protocol |
| **USB provisioning** writes the Wi-Fi credentials and device keys. | Plugging the device in counts as physical consent. The flow is scriptable and needs no phone app. BLE provisioning comes later. | hardware §7 |
| **OTA** uses an HTTP push for development and an HTTPS pull for releases, with rollback on. | Wireless build-to-run takes about 20 s. A bad image rolls back automatically. | hardware §5 |
| **No eFuse burning** (secure boot or flash encryption) on prototypes. | Burning is irreversible and can brick development boards. Signed-app verification is optional. | hardware §5 |

## Privacy and security principles

- Orchestrator credentials stay on the host, in the OS keychain or a 0600 file. They never go to the device.
- The device receives only what it displays, including task and project names, phase, quota percentages
  and its own opt-in voice transcript. It never receives orchestrator conversation history, diffs, paths,
  tool arguments or account identifiers.
- Each device has its own revocable keys, issued over USB.
- Nothing personal is committed: no Wi-Fi credentials, tokens, MAC addresses or user paths. Fixtures use invented data.
- Device actions that change orchestrator state need a separately granted operate credential on the bridge
  and confirmation on the device.

## Voice

The opt-in v1.2 pipeline keeps recording and playback on the device connection and runs Whisper and
speech synthesis on the bridge host. The bridge can describe its own state without an LLM. For a
reply, a free-text answer or a new thread, the device shows the transcript for hold-to-confirm and
the bridge checks the device grant and target before dispatching with that environment's T3 operate session.

A short Waveshare **PWR** press starts a voice session. Firmware uses microphone levels to end
capture after 650 ms of quiet following speech. A second press finishes early. Holding **BOOT**
or the on-screen Speak control uses the same protocol with release to finish.

Voice is off by default. Run `pebble voice setup` to download and verify the speech model, then
enable it with `pebble config set voice.enabled true`. Reconnect the device to pick up the capability.
Audio processing uses private temporary files, and the bridge audit records only the action, time,
opaque task ID and outcome. Confirmed prompts and answers become normal T3 conversation content.
[Bridge setup](../bridge/README.md#voice) · [Wire protocol](protocol.md#voice-v12-opt-in)
