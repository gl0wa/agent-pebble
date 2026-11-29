<img src="assets/icon.svg" width="64" height="64" alt="">

# AgentPebble

An open-source ambient companion device for AI coding agents. A small round touchscreen on your desk
shows what your agents are doing at a glance:
- running tasks, subagents and their progress;
- who needs your attention (approvals, questions, failures);
- how much of your Claude, Codex and other subscription quotas is left, and when each resets.

> **Status: early prototype.** See [docs/roadmap.md](docs/roadmap.md).

## How it works

```
T3 Code (and later other orchestrators) ──► bridge (on your computer) ──Wi-Fi──► device (ESP32-S3 + LVGL)
```

- The **bridge** connects to T3 Code with a read-only token. It turns threads, subagents, pending requests and
  quota windows into a small device protocol, so your credentials and transcripts never leave your computer.
- The **firmware** renders that protocol with LVGL. The same UI code also runs in a **desktop simulator**.

Read more in [Architecture](docs/architecture.md) and [Protocol](docs/protocol.md).

## Hardware

| Board | Status |
|---|---|
| Waveshare ESP32-S3-Touch-AMOLED-1.75C (466×466 round AMOLED) | First target |
| M5Stack CoreS3 SE, M5Stack Core2 | Planned |
| Desktop simulator (macOS/Linux, SDL2) | Planned with the prototype |

## Contributing

Humans and AI agents alike: start with [AGENTS.md](AGENTS.md).

## License

[MIT](LICENSE). Third-party components keep their own licenses; see `THIRD_PARTY_NOTICES.md`.
