<img src="assets/icon.svg" width="64" height="64" alt="">

# AgentPebble

[![CI](https://github.com/gl0wa/agent-pebble/actions/workflows/ci.yml/badge.svg)](https://github.com/gl0wa/agent-pebble/actions/workflows/ci.yml)
[![GitHub release](https://img.shields.io/github/v/release/gl0wa/agent-pebble)](https://github.com/gl0wa/agent-pebble/releases)
[![MIT license](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

An open-source ambient companion device for AI coding agents. A small round touchscreen on your desk
shows what your agents are doing at a glance:
- running tasks, subagents and their progress;
- who needs your attention (approvals, questions, failures);
- how much of your Claude, Codex and other subscription quotas is left, and when each resets.

**[Illustrated device guide](docs/device-guide.md)** · Setup, screens, approvals, voice, power controls, and bridge settings.

> **Status: early prototype.** See [docs/roadmap.md](docs/roadmap.md).

## How it works

```
T3 Code, Muse Code, Claude Code, Codex CLI ──► bridge (on your computer) ──Wi-Fi──► device (ESP32-S3 + LVGL)
```

- The **bridge** connects to T3 Code with a read-only token. It turns threads, subagents, pending requests and
  quota windows into a small device protocol, so your credentials and transcripts never leave your computer.
- The **firmware** renders that protocol with LVGL. The same UI code also runs in a **desktop simulator**.

[Home, phone hotspot and self-hosted access](docs/roaming.md) · [Private gateway](docs/gateway.md) · [Agent integrations](docs/adapters.md)

T3 supports opt-in actions and voice. The standalone adapters report activity, including
Meta Muse headless runs. No provider credentials are needed on the device.

Read more in [Architecture](docs/architecture.md) and [Protocol](docs/protocol.md).

## Hardware

| Board | Status |
|---|---|
| Waveshare ESP32-S3-Touch-AMOLED-1.75C (466×466 round AMOLED) | First target |
| M5Stack CoreS3 SE, M5Stack Core2 v1.0 and v1.1 | Compile-tested |
| Desktop simulator (macOS/Linux, SDL2) | Available |

See the [release and web flasher guide](docs/release.md) for installation.

## Contributing

Humans and AI agents alike: start with [AGENTS.md](AGENTS.md).

## License

[MIT](LICENSE). Third-party components keep their own licenses; see `THIRD_PARTY_NOTICES.md`.
