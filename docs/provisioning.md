# Provisioning and OTA (device ↔ host tools)

How the web flasher and bridge CLI talk to Transport v2 firmware.

## Browser Wi-Fi setup

Open the HTTPS web flasher in desktop Chrome or Edge. You can use **Set up Wi-Fi** after flashing
or on an ESP32-S3 already running AgentPebble. Close the flasher dialog or any serial monitor and
leave the device plugged in over USB.

1. Select **Connect device** and choose the AgentPebble USB port. Check the board, firmware, and Wi-Fi state.
2. Enter the SSID and password. Leave the password blank for an open network. The form starts with the
   device's current bridge address, which defaults to `auto` for mDNS. Enter `host:port` if you need to
   specify the bridge.
3. Select **Save and connect to Wi-Fi**. The page sends the settings directly to the device over USB,
   clears the password field, and checks for an IP address for up to 30 seconds. The browser releases USB
   when setup finishes or you leave the page.
4. Leave the USB cable connected and run `pebble enroll --port <port>` on the bridge computer to create
   and install the device keys. See the [bridge README](../bridge/README.md#commands) for CLI setup and usage.

On a Core2 with USB-to-UART or a browser without Web Serial, use `pebble provision` over USB before enrolling,
or supply the Wi-Fi options to `pebble enroll`. See the [bridge commands](../bridge/README.md#commands).

## USB console provisioning

Plugging the device in over USB acts as the user's physical consent to pair it. The firmware listens for
**line commands** on the USB console. Normal log output is interleaved on the same port, so
every response line starts with a unique prefix that host tools match on.

- Commands are single lines terminated by `\n` and start with `pebble.`. The web flasher and bridge CLI
  cap each command at 512 bytes, including the newline.
- Responses are one line, either `PEBBLE_OK <json>` or `PEBBLE_ERR <message>`, sent within 2 s.

| Command | Response | Effect |
|---|---|---|
| `pebble.info` | `PEBBLE_OK {"device":"pebble-a1b2","board":"ws_amoled_175c","fw":"0.1.0","wifi":"connected","ip":"192.168.1.23","bridge":"auto","enrolled":false,"tv":2}` | Read-only status. Enrolled devices also report `device_id` and `gen`. |
| `pebble.provision {"wifi_ssid":"…","wifi_pass":"…","bridge":"auto"}` | `PEBBLE_OK {}` | Stores Wi-Fi settings and the bridge address in NVS and restarts Wi-Fi. Omitted fields keep their current values. |
| `pebble.enroll` with a [Transport v2 enrollment record](protocol.md#usb-enrollment-pebbleenroll-replaces-pebbleprovision-for-keys) | `PEBBLE_OK {"device_id":"…","gen":1}` | Installs device keys and confirms the running image. The bridge CLI manages the enrollment record. |
| `pebble.confirm` | `PEBBLE_OK {}` | Confirms the running image over USB without enrolling again. |
| `pebble.forget` | `PEBBLE_OK {}` | Erases the Wi-Fi settings and enrollment (a factory reset of the config). |
| `pebble.reboot` | `PEBBLE_OK {}` | Restarts the device after flushing. |
| `pebble.ble` | `PEBBLE_OK {"ble":"rebooting"}` (or `"active"`) | Starts BLE provisioning (see below). |

- The device never echoes or logs the Wi-Fi password or enrollment keys.
- `device` is the short label. It doubles as the mDNS hostname `pebble-xxxx.local`.

## BLE provisioning

Wi-Fi can also be set over Bluetooth LE with Espressif's provisioning protocol
(`espressif/network_provisioning`). Use the **ESP BLE Provisioning** app (iOS, Android),
`esp_prov.py` from ESP-IDF, or `pebble provision --ble`. Use USB enrollment to install the device keys.

- **When it runs.** Automatically at boot when no Wi-Fi SSID is stored, or on demand through `POST /provision/ble`
  or `pebble.ble`. A normal boot gives the Bluetooth RAM back to the heap, so an on-demand request reboots
  into provisioning (about 7 s). It stops after success, or after **10 minutes**. Then NimBLE and the controller
  are de-initialised and their RAM is released. If a Wi-Fi network is already stored, the device stays on it
  during provisioning, so the signed `POST /info` keeps working. The bridge WebSocket pauses until provisioning ends.
- **Advertised name:** `PROV_pebble-xxxx` (the ESP app filters on the `PROV_` prefix).
- **Security:** version 1 (X25519 key exchange, AES-CTR) with a **random 6-digit proof of possession (PIN)**,
  new every session. The screen shows it in the provisioning state (`PEBBLE_CONN_PROVISIONING`, detail
  `PROV_pebble-xxxx 123456`). A signed `POST /info` also returns it as `ble.pin` while provisioning runs.
- **Wi-Fi:** the standard `prov-scan` and `prov-config` endpoints. The device stores the credentials in its own
  config (NVS namespace `pebble`) only after it has joined the network. Wrong credentials are reported to the
  client, which can send new ones. The copy the provisioning manager writes to the Wi-Fi driver's NVS is erased
  when provisioning ends and again at every boot (in case a session crashed), so `pebble.forget` still erases
  everything.

`POST /info` reports `ble`: `state` (`active` or `off`), `pin` (only while active), `last` (the outcome of the
last session: `running`, `wifi connected`, `timeout`, `stopped`, or the failing step and its error) and `heap`
(internal free bytes before, with BLE up, the minimum, and after de-init).

## Device HTTP API (LAN, port 80)

The bridge signs management requests using the enrolled administration key and a single-use challenge.
See [Transport v2 HTTP management](protocol.md#http-management-port-80-review-67-exact-formats).

| Endpoint | Purpose |
|---|---|
| `POST /info` | Same JSON as `pebble.info`, plus `partition`, `uptime`, `heap`, `psram`, `rssi`. |
| `POST /ota` | The body is the raw app image (`build/agentpebble.bin`). It is streamed to the next OTA slot with SHA verification. The device replies `200 {"ok":true}` and then reboots. During the upload it shows progress. |
| `POST /reboot` | Reboot. |
| `POST /provision/ble` | Start BLE provisioning: `200 {"ok":true,"ble":"rebooting"}`, or `"active"` if it already runs. |

**Rollback.** A new image becomes valid after 30 seconds of sustained local health and either a completed v2
bridge session or local confirmation over USB. An image that is still unhealthy after 120 seconds rolls back.
A healthy image awaiting confirmation rolls back at the next reboot.

The bridge stores enrollment records in `~/.config/agentpebble/devices.json` (mode 0600), keyed by `device_id`.
