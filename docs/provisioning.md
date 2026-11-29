# Provisioning and OTA (device ↔ host tools)

How the bridge CLI (`pebble provision`, `pebble ota`) talks to the firmware. Draft v1.

## USB console provisioning

Plugging the device in over USB acts as the user's physical consent to pair it. The firmware listens for
**line commands** on the USB-Serial/JTAG console. Normal log output is interleaved on the same port, so
every response line starts with a unique prefix that host tools match on.

- Commands are single lines terminated by `\n`, at most 512 bytes, and start with `pebble.`.
- Responses are one line, either `PEBBLE_OK <json>` or `PEBBLE_ERR <message>`, sent within 2 s.

| Command | Response | Effect |
|---|---|---|
| `pebble.info` | `PEBBLE_OK {"device":"pebble-a1b2","board":"ws_amoled_175c","fw":"0.1.0","wifi":"connected","ip":"192.168.1.23","bridge":"auto","provisioned":true}` | Read-only status. |
| `pebble.provision {"wifi_ssid":"…","wifi_pass":"…","token":"<64 hex>","bridge":"auto"}` | `PEBBLE_OK {}` | Stores the settings in NVS and restarts Wi-Fi. `bridge` is `auto` (mDNS) or `host:port`. Fields left out keep their current value. |
| `pebble.forget` | `PEBBLE_OK {}` | Erases the Wi-Fi settings and token (a factory reset of the config). |
| `pebble.reboot` | `PEBBLE_OK {}` | Restarts the device after flushing. |

- The device never echoes `wifi_pass` or `token` back, and never logs them.
- `device` is `pebble-` plus the last 4 hex characters of the Wi-Fi MAC. It doubles as the mDNS hostname `pebble-xxxx.local`.

## Device HTTP API (LAN, port 80)

Every endpoint requires `Authorization: Bearer <device token>`, the same token used for the bridge WebSocket.

| Endpoint | Purpose |
|---|---|
| `GET /info` | Same JSON as `pebble.info`, plus `partition`, `uptime`, `heap`, `psram`, `rssi`. |
| `POST /ota` | The body is the raw app image (`build/agentpebble.bin`). It is streamed to the next OTA slot with SHA verification. The device replies `200 {"ok":true}` and then reboots. During the upload it shows progress. |
| `POST /reboot` | Reboot. |

**Rollback:** a new image boots as pending-verify. It marks itself valid only once it has connected to the bridge
or run healthy for 60 s. If it crashes or resets before then, the bootloader rolls back to the previous image.

The bridge stores device tokens in `~/.config/agentpebble/devices.json` (mode 0600), keyed by `device` id.
