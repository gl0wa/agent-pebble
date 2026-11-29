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
| `pebble.ble` | `PEBBLE_OK {"ble":"rebooting"}` (or `"active"`) | Starts BLE provisioning (see below). |

- The device never echoes `wifi_pass` or `token` back, and never logs them.
- `device` is `pebble-` plus the last 4 hex characters of the Wi-Fi MAC. It doubles as the mDNS hostname `pebble-xxxx.local`.

## BLE provisioning

For users without the bridge CLI or a USB cable: Wi-Fi, the bridge token and the bridge address can be set over
Bluetooth LE with Espressif's provisioning protocol (`espressif/network_provisioning`). Any standard client
works: the **ESP BLE Provisioning** app (iOS, Android) or `esp_prov.py` from ESP-IDF.

- **When it runs.** Automatically at boot when no Wi-Fi SSID is stored, or on demand through `POST /provision/ble`
  or `pebble.ble`. A normal boot gives the Bluetooth RAM back to the heap, so an on-demand request reboots
  into provisioning (about 7 s). It stops after success, or after **10 minutes**. Then NimBLE and the controller
  are de-initialised and their RAM is released. If a Wi-Fi network is already stored, the device stays on it
  during provisioning, so `GET /info` keeps working. The bridge WebSocket pauses until provisioning ends.
- **Advertised name:** `PROV_pebble-xxxx` (the ESP app filters on the `PROV_` prefix).
- **Security:** version 1 (X25519 key exchange, AES-CTR) with a **random 6-digit proof of possession (PIN)**,
  new every session. The screen shows it in the provisioning state (`PEBBLE_CONN_PROVISIONING`, detail
  `PROV_pebble-xxxx 123456`).
  `GET /info` also returns it as `ble.pin` while provisioning runs, so a host that already holds the device
  token can drive the session.
- **Wi-Fi:** the standard `prov-scan` and `prov-config` endpoints. The device stores the credentials in its own
  config (NVS namespace `pebble`) only after it has joined the network. Wrong credentials are reported to the
  client, which can send new ones. The copy the provisioning manager writes to the Wi-Fi driver's NVS is erased
  when provisioning ends and again at every boot (in case a session crashed), so `pebble.forget` still erases
  everything.
- **`proto-ver`** reports `{"pebble":{"ver":"1","cap":["pebble-token"]},"prov":{…}}`.

### Custom endpoint `pebble-token`

It sets the bridge settings with the same validation as `pebble.provision`. The client encrypts the payload with
the session, as for `prov-config` (in `esp_prov.py`, `security.encrypt_data()`).

| | Payload (UTF-8 JSON) |
|---|---|
| Request | `{"token":"<64 hex>","bridge":"auto"}`. Both fields are optional. `bridge` is `auto` (mDNS) or `host:port`. Wi-Fi fields are rejected: send them through `prov-config`. |
| Response | `{"ok":true,"device":"pebble-xxxx"}`, or `{"ok":false,"error":"token must be 64 hex chars"}` |

Send `pebble-token` before `prov-config`. The ESP phone app sets Wi-Fi only, because it cannot call custom
endpoints, so the token still has to come from a host: over USB (`pebble provision`), or over BLE with an
`esp_prov`-based client such as `firmware/tools/ble_prov.py` (see `firmware/README.md`). The bridge CLI has no BLE command yet.

`GET /info` reports `ble`: `state` (`active` or `off`), `pin` (only while active), `last` (the outcome of the
last session: `running`, `wifi connected`, `timeout`, `stopped`, or the failing step and its error) and `heap`
(internal free bytes before, with BLE up, the minimum, and after de-init).

## Device HTTP API (LAN, port 80)

Every endpoint requires `Authorization: Bearer <device token>`, the same token used for the bridge WebSocket.

| Endpoint | Purpose |
|---|---|
| `GET /info` | Same JSON as `pebble.info`, plus `partition`, `uptime`, `heap`, `psram`, `rssi`. |
| `POST /ota` | The body is the raw app image (`build/agentpebble.bin`). It is streamed to the next OTA slot with SHA verification. The device replies `200 {"ok":true}` and then reboots. During the upload it shows progress. |
| `POST /reboot` | Reboot. |
| `POST /provision/ble` | Start BLE provisioning: `200 {"ok":true,"ble":"rebooting"}`, or `"active"` if it already runs. |

**Rollback:** a new image boots as pending-verify. It marks itself valid only once it has connected to the bridge
or run healthy for 60 s. If it crashes or resets before then, the bootloader rolls back to the previous image.

The bridge stores device tokens in `~/.config/agentpebble/devices.json` (mode 0600), keyed by `device` id.
