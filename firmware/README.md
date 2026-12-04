# AgentPebble firmware

ESP-IDF project for the AgentPebble device. The first board is the **Waveshare ESP32-S3-Touch-AMOLED-1.75C**
(ESP32-S3R8 with 8 MB octal PSRAM, 32 MB quad flash, a CO5300 466x466 QSPI AMOLED, a CST9217 touch controller
and an AXP2101 PMU).

```
firmware/
  CMakeLists.txt                  project "agentpebble" -> build/agentpebble.bin; board selection
  sdkconfig.defaults              common settings (PSRAM, 240 MHz, -O2, rollback, console, memory budget, TLS-PSK)
  sdkconfig.defaults.<board>      per-board settings (flash, PSRAM mode, partition table)
  sdkconfig.defaults.dev          opt-in developer profile (-DPEBBLE_PROFILE=dev): POST /debug, allow-downgrade
  partitions/<board>.csv
  config/lv_conf.h                the one LVGL config shared with the simulator
  main/                           platform: LVGL task, NVS config, USB console, Wi-Fi/SNTP/mDNS,
                                  bridge WSS/TLS-PSK client, signed HTTP management API, signed OTA
    pebble_enroll.c, pebble_http_auth.c   pure C (cJSON + mbedTLS), also unit-tested on the host by sim/
  components/pebble_app/          platform-independent app core + UI (also built by sim/)
  components/board_ws_amoled_175c board support: panel, touch, PMU, LVGL display/indev glue
  tools/ws_test_server.mjs        stand-in for the bridge's device WebSocket (bring-up and tests)
```

## Prerequisites

- ESP-IDF **v5.5.x** installed and exported: `. $IDF_PATH/export.sh` (for example `~/esp/esp-idf`).
- The board, connected over USB-C (native USB-Serial/JTAG; on macOS the port is `/dev/cu.usbmodem*`).
- Component dependencies (Waveshare BSP 3.0.0, LVGL 9.5.0, mdns, esp_websocket_client) are fetched by the
  IDF component manager on the first build and pinned in `dependencies.lock`.

## Build and flash

The S3 boards build **signed apps** (Secure Boot V2 RSA-PSS-3072 image format, verified on update only; no
secure boot, no eFuses: design review #9). A build needs the signing key, which never goes into the repo:

```sh
cd firmware
idf.py -B build -DPEBBLE_SIGNING_KEY=$HOME/.config/agentpebble/signing/dev-rsa3072.pem build
# or: export PEBBLE_SIGNING_KEY=<path>; idf.py build
```

Without a key the configure step stops with an error. `-DPEBBLE_UNSIGNED=ON` builds an unsigned developer
image instead (signed-app checks off); a signed device rejects it over OTA, so it installs over USB only.

| Option | Effect |
|---|---|
| `-DPEBBLE_SIGNING_KEY=<pem>` | RSA-3072 key; sets `CONFIG_SECURE_BOOT_SIGNING_KEY` through a generated `build/sdkconfig.defaults.signing` |
| `-DPEBBLE_UNSIGNED=ON` | unsigned developer image |
| `-DPEBBLE_PROFILE=dev` | also applies `sdkconfig.defaults.dev`: `POST /debug` and `allow-downgrade` OTA (never ship it) |
| `-DPEBBLE_FW_SEQ=<n>` | release sequence in the app descriptor (default from `version.txt`: x.y.z -> x*1000000+y*1000+z) |
| `-DPEBBLE_BOARD_ID=<id>` | board id in the app descriptor (default `PEBBLE_BOARD`) |

These options own their Kconfig values: CMake drops them from the build's `sdkconfig` on every configure, so
switching the profile or the key in an existing build directory takes effect.

**Keys.** `pebble keys init` (bridge CLI) creates the developer key at
`~/.config/agentpebble/signing/dev-rsa3072.pem` (mode 0600). By hand:
`espsecure.py generate_signing_key --version 2 --scheme rsa3072 <path>`. Check a build with
`espsecure.py signature_info_v2 build/agentpebble.bin` (exactly one signature block). A signed app accepts OTA
images signed with **its own** key only, so moving a device between keys (developer to release, or after a key
loss) goes over USB.

**App descriptor.** `pebble_app_desc_t` (main/pebble_ota.c, 36 bytes, little-endian) sits right after
`esp_app_desc_t` at image offset 288: `char magic[4] = "PBDS"; uint32 ver = 1; char board_id[24]; uint32 seq`.

```sh
idf.py -p /dev/cu.usbmodem101 flash monitor    # Ctrl-] quits the monitor
```

`idf.py flash` writes the bootloader, the partition table, `otadata` (reset to boot `factory`) and the app into the
`factory` slot. The generated `sdkconfig` lives in the build directory, so to change an option, edit
`sdkconfig.defaults*` and rebuild from scratch (`idf.py fullclean build`), or use `idf.py menuconfig` for a
throwaway experiment.

The version comes from `version.txt`. Override it for a one-off build in a separate build directory:
`idf.py -B build-test -DPROJECT_VER=0.1.1-test build`.

**The first flash erases the factory firmware.** Back the flash up first (see below).

## Monitor

`idf.py -p <port> monitor` works. Opening the port does not reset the board, unless the tool toggles RTS
(esptool and `idf.py monitor` do). Only one program can hold the port at a time, so close the monitor before
running `pebble provision`.

Boot logs show the partition, the image state, `free heap` (internal and PSRAM), `touch down/up` events and
`PWR key short press`. The console uses the driver-less USB-Serial/JTAG path: output written while no host is
reading is dropped, not queued. After the first flash, prefer the network: warnings and errors arrive at the
bridge as `log` frames, and `/info` (signed) reports health.

If the board stops answering on USB (esptool says "No serial data received"), hold BOOT while you replug USB.
That forces ROM download mode, and you can then flash with `--before no_reset`.

## USB console commands

These follow the line protocol in `docs/provisioning.md`. Each reply is one line, `PEBBLE_OK <json>` or
`PEBBLE_ERR <message>`, and replies are interleaved with the log output. Lines are at most 768 bytes.

| Command | Effect |
|---|---|
| `pebble.info` | Label, `device_id` and `gen` (when enrolled), board, firmware, Wi-Fi state, IP, bridge setting |
| `pebble.enroll {"v":2,"gen":3,"bridge_id":"…","device_id":"…","k_link":"…","k_admin":"…","bridge":"auto","wifi_ssid":"…","wifi_pass":"…"}` | Transport v2 pairing (below) |
| `pebble.provision {"wifi_ssid":"…","wifi_pass":"…","bridge":"auto"}` | Adds or updates a saved Wi-Fi network (up to 4, see [Several Wi-Fi networks](../docs/provisioning.md#several-wi-fi-networks)), and the bridge address. `"wifi_forget":"…"` removes one. A `token` is refused with `PEBBLE_ERR use pebble.enroll` |
| `pebble.confirm` | Confirms a freshly updated image locally (see "Image validity") |
| `pebble.forget` | Erases Wi-Fi and the enrollment (the OTA version floor survives) |
| `pebble.reboot` | Restarts the device |
| `pebble.ble` | Starts BLE provisioning (reboots into it; see below) |
| `pebble.bench` | Development: full-screen and 120x120 redraw rate |
| `pebble.selftest` | Development: write/read test of the flash above 16 MB (the `assets` partition) |

**Enrollment.** The saved Wi-Fi networks, the bridge address and the enrollment (`bridge_id`, `device_id`, `k_link`,
`k_admin`, `gen`) are one versioned record, stored as a single NVS blob (plus a single-network v1 copy for
images reached by an OTA rollback), so `pebble.enroll` commits everything in one
write and replies `PEBBLE_OK {"device_id":"…","gen":3}` only after that commit. Re-sending the same `gen` with
the same content is idempotent (a lost acknowledgement is safe to retry); a lower `gen`, or the same `gen` with
different keys, is refused. Without `device_id` on the first enrollment the device generates one. A successful
enrollment erases the v1 bearer token from NVS and counts as the local confirmation of a pending image.
Secrets are wiped from memory after use and never echoed or logged. The normal way is the bridge CLI:

```sh
cd bridge && npx tsx bin/pebble enroll --port /dev/cu.usbmodem101 [--bridge auto|host:port] [--ssid <ssid> --wifi-pass-file <path>]
```

## Device HTTP API and OTA (transport v2)

Once the device has Wi-Fi and is enrolled, it serves port 80 as `pebble-xxxx.local`. Every route is `POST` with
no query string. `POST /challenge {"nonce":"<32 hex>"}` returns a single-use challenge (30 s, at most 4
outstanding, none survive a reboot) and a MAC that authenticates the device. The real request then carries
`Authorization: Pebble-HMAC id=…,challenge=…,sig=…`, `X-Content-SHA256`, `X-Pebble-Flags` (`-` or
`allow-downgrade`) and an exact `Content-Length`; every reply after authentication carries `X-Pebble-MAC`.
The formats are in `docs/protocol.md` ("HTTP management"), with shared test vectors in
`protocol/vectors/http-v2.json` (checked on the host by `ctest --test-dir sim/build -R http_auth`).

| Route | Body | Effect |
|---|---|---|
| `/challenge` | `{"nonce":"…"}` | issues a challenge (unsigned request) |
| `/info` | empty | health: partition, image_state, `ota` (seq, floor, validity), heap, psram, rssi, power, frames, … |
| `/ota` | the signed app image | signed OTA (below) |
| `/reboot` | empty | restarts (refused while an OTA runs) |
| `/provision/ble` | empty | reboots into BLE provisioning |
| `/debug` | `{"op":…}` | developer profile only (below) |

The server handles one request per connection and one connection at a time (it is the single management
worker), with absolute deadlines: 10 s for the headers, 5 s for small bodies, 180 s for an OTA upload, and at
most 10 s without data. Use the bridge CLI, which signs requests and verifies the replies:

```sh
cd bridge && bin/pebble ota <device ip>        # also: bin/pebble info / reboot
```

**OTA order.** The device streams exactly the signed `Content-Length` into the inactive slot while hashing,
requires the signed SHA-256, then calls `esp_ota_end` (RSA-PSS-3072 against the running app's key), requires
`esp_image_verify` to report exactly the uploaded length, then checks `board_id` and the version floor from
the verified slot's descriptor, and only then switches the boot slot, replies and reboots. The floor is
`max(running seq, NVS floor)`; `allow-downgrade` is honoured only by developer-profile builds.

**Image validity.** A new image boots `pending_verify`. It is marked valid after 30 s of sustained local health
(the UI loop running, internal heap above 10 KB with a 4 KB block) **and** either a v2 bridge session (a hello
with the enrolled `bridge_id`) or a local confirmation (`pebble.confirm` or `pebble.enroll` over USB). Only
then does the NVS version floor advance. If the image is still unhealthy at 120 s it rolls back; a healthy but
unconfirmed image stays pending, and the next reboot returns to the previous slot. `/info` reports the result
under `ota.validity`. To test the rollback path, build an image that aborts 5 s after boot:
`idf.py -B build-rb -DPEBBLE_ROLLBACK_TEST=1 -DPEBBLE_PROFILE=dev -DPEBBLE_SIGNING_KEY=… build` and OTA it.

## BLE provisioning

`main/pebble_ble_prov.c` implements the BLE flow in `docs/provisioning.md` with `espressif/network_provisioning`
(NimBLE, security 1, a random 6-digit PIN on the screen). **BLE sets Wi-Fi only**: the former custom
endpoint `pebble-token` is disabled (transport v2, R3), because a 6-digit PoP can be guessed offline. It runs
automatically when no SSID is stored, and on demand through `POST /provision/ble` or `pebble.ble`. It stops
after success, or after 10 minutes.

**RAM.** BLE only exists in a provisioning boot. On every other boot, `pebble_ble_prov_boot()` calls
`esp_bt_mem_release(ESP_BT_MODE_BTDM)` right after the config loads. That is irreversible until reset, which is
why an on-demand request sets an RTC flag and reboots. After a session, `network_prov_mgr_deinit()` stops NimBLE
and the controller, and the BT RAM is released too. The bridge WebSocket waits while BLE is up: both together
would not fit in internal RAM. `sdkconfig.defaults` keeps NimBLE lean (one connection, peripheral only, host
memory in PSRAM, controller code out of IRAM with `CONFIG_BT_CTRL_RUN_IN_FLASH_ONLY`).

Measured on ws_amoled_175c (internal free bytes, `/info` `heap` and `ble.heap`):

| | Internal free |
|---|---|
| fw 0.2.0 without BLE support, bridge connected | ~44.0 KB |
| With BLE support, BT RAM released at boot, bridge connected | ~38.7 KB |
| Provisioning boot, before BLE starts (bridge paused) | 40.6–42.9 KB |
| BLE advertising / session open with Wi-Fi up | 17.5–19.8 / ~15.2 KB, minimum ~10.1 KB |
| After de-init and release, before the bridge reconnects | 52.4–54.7 KB |
| Bridge connected again | ~39.6 KB |

The image grows by about 305 KB (1,775,024 to 2,087,264 bytes). Static internal RAM (DIRAM) grows by about
9 KB, and about 4.8 KB of that (the BT `.bss`) returns to the heap on release.

**Testing from a Mac without a phone.** `esp_prov.py` from ESP-IDF talks BLE through `bleak`. Install it in a
virtualenv (`pip install bleak protobuf cryptography`) and set `IDF_PATH`. The first scan prompts for
Bluetooth permission for the terminal app. Read the PIN from the screen, or from `/info` (`ble.pin`):

```sh
# pebble.ble over USB, a signed POST /provision/ble, or no Wi-Fi stored: reboots into provisioning
python $IDF_PATH/tools/esp_prov/esp_prov.py --transport ble --service_name PROV_pebble-xxxx \
    --sec_ver 1                                       # prompts for the PIN; scans, then prompts for SSID and password
```

`tools/ble_prov.py` predates transport v2: it reads the PIN through the v1 `GET /info` and calls the removed
`pebble-token` endpoint, so it no longer works as is.

Without `--wifi`, the session stays open until the 10-minute timeout. The Espressif **ESP BLE Provisioning** app
(iOS and Android) works too: choose BLE, pick `PROV_pebble-xxxx`, and enter the PIN. It sets Wi-Fi only.

The screen shows provisioning as the app state `PEBBLE_CONN_PROVISIONING`, with the detail
`"PROV_pebble-xxxx 123456"`. `hal->start_provisioning` (for example, a long-press gesture in the app) takes the
same on-demand path as `POST /provision/ble`. At boot and after every session, the firmware erases the copy of
the credentials that the provisioning manager writes into the Wi-Fi driver's own NVS.

## Development endpoints (developer profile)

`CONFIG_PEBBLE_DEBUG_ENDPOINTS` is **off by default** (R7). The developer profile turns it on, together with
`CONFIG_PEBBLE_ALLOW_DOWNGRADE`:

```sh
idf.py -B build-dev -DPEBBLE_PROFILE=dev -DPEBBLE_SIGNING_KEY=$HOME/.config/agentpebble/signing/dev-rsa3072.pem build
```

It adds one signed route, `POST /debug`, whose JSON body selects the operation:

| Body | Effect |
|---|---|
| `{"op":"crash","kind":"panic\|abort\|wdt"}` | crash on purpose to test crash reports |
| `{"op":"sound","cue":"done\|attention\|error"}` | play a cue through the HAL |
| `{"op":"wake"}` | the call a pick-up makes: `pebble_app_on_wake(PICKUP)` |
| `{"op":"kv","key":"volume"}` / `{"op":"kv","key":"volume","value":"40"}` | read / write an app setting |
| `{"op":"ptt","ms":5000}` / `{"op":"ptt","state":"down\|up"}` | push-to-talk (the whole app voice path) |
| `{"op":"bridge","value":"host:port\|auto"}` | point the device at another bridge (persisted) |
| `{"op":"bench"}` | full-screen and 120x120 redraw rate (about 9 s) |

## Board features (ws_amoled_175c)

`/info` adds `pm` (panel on/off, total panel-off time), `pmu` (VBAT, VBUS and VSYS in mV, PWR-key registers),
`audio` (volume, cues played, internal RAM used, plus `mic` and `stream` counters, see "Voice audio"), `imu` (last
sample in g, tilt from the rest position, wakes), `ws_bin` (binary WebSocket frames and bytes sent/received, sends
dropped, free TX queue slots) and `heap_boot` (internal free RAM at four boot stages).

**Settings.** The app persists `settings` through `hal->kv_set` into NVS namespace `app` (string values, keys of
at most 15 bytes). `kv_get("device_id")` is read-only and derived from the Wi-Fi MAC. The board reads two keys
itself: `volume` (0–100, default 60, 0 = silent) and `pickup_wake` (`1`/`0` or `true`/`false`, default on).

**Crash reports.** A wrapper around `esp_panic_handler` (`-Wl,--wrap`) stores the exception PC, up to 12
backtrace addresses, the task name and the core in RTC no-init memory. If the next boot's reset reason is a
panic, interrupt or task watchdog, or brownout (the task watchdog only logs by default and does not reset), `hal->crash_report()` returns one protocol v1.1 `crash` frame
(`reason`, `fw`, `pc`, `bt`, `task`, `at` = boot time once the clock is valid), and the app sends it after
`hello`. A brownout frame has no PC. `/info` shows the frame as `crash` (with `sent`). Decode addresses with
`xtensa-esp32s3-elf-addr2line -pfiaC -e build/agentpebble.elf <pc> <bt…>` against the matching ELF. The ELF core dump
to flash is disabled: on an interrupt-watchdog panic, writing it faulted in `xthal_window_spill` ("Re-entered core
dump!"), while the RTC record worked for panic, abort and watchdog alike. A nested panic like that one is reported
as `nested`/`nested_pc`.

**Audio cues.** The ES8311 codec and the NS4150B amplifier (PA enable on GPIO46) play three procedurally
synthesised FM cues, 16 kHz mono, each under 400 ms: `done` (rising C6–G6), `attention` (A6–E6–A6 pulses) and
`error` (falling A5–D#5 tritone). They are rendered into PSRAM at boot. The audio task plays them from a queue, so
`play_sound()` never blocks. A codec is opened per job and closed afterwards, which mutes the DAC, drops the PA
enable, powers the ADC down and stops the I2S clocks.

**Voice audio (protocol v1.2).** `board_audio.c` also implements `hal->mic_capture`, `mic_level` and
`audio_stream`. I2S0 is one full-duplex pair (TX → ES8311, RX ← ES7210, same BCLK/WS), but only one direction runs
at a time: one task (stack in PSRAM) runs one job from its queue: a cue, a stream, or the mic. Starting the mic
stops a stream; cues are dropped while either runs.

- **Mic:** ES7210 MIC1/MIC2 (the two MEMS mics, I2S left/right) at 16 kHz, PGA 30 dB, a 100 Hz high-pass
  (biquad), the two channels mixed (one alone if the other is 30 dB weaker, i.e. dead), +12 dB digital gain with
  a clip counter, the first 100 ms dropped (ADC and filter settling), then 40 ms frames (1280 bytes PCM16 LE).
  The frames go to `pebble_bridge_send_bin`, which queues them in PSRAM in the same FIFO as the text frames, so
  voice.start → PCM → voice.end stay in order; `mic_capture(false)` returns once the last frame is queued.
  `mic_level` is the frame RMS mapped from -60..-10 dBFS to 0..100, fast attack, slow release. Tuning keys (NVS
  `app`, read at each start): `mic_ch` (0 auto, 1 left, 2 right), `mic_pga` (0–37 dB), `mic_gain` (-12..30 dB).
- **Stream:** binary frames from the bridge go to `pebble_board_audio_rx()` and into a 128 KB PSRAM ring
  (4 s at 16 kHz), but only between `audio_stream(true, rate)` and `audio_stream(false, …)`; otherwise they are
  dropped (`stream.dropped`). Playback starts at 200 ms buffered (or 1.5 s, or at the end), with a 5 ms fade-in,
  15 ms of lead silence for the amplifier and an 80 ms silent tail before the close. After an underrun it
  rebuffers 100 ms. If the bridge sends faster than real time and the ring fills, the WebSocket task waits (up to
  400 ms per piece) so TCP pushes back; only then is audio dropped (`stream.overflow`). `audio_stream(false, 0)`
  plays out what is buffered; `audio_stream(false, 1)` drops it (the user closed the card). Volume is kv `volume`;
  0 discards the stream silently.
- **Counters** (`GET /info` `audio`): `mic` {captures, frames, drops, ms, first_ms, ch, rms_l_db, rms_r_db, rms_db,
  peak_db, clips, rx_ovf, errors}; `stream` {rx, streams, bytes_in, dropped, overflow, underruns, dma_underflow,
  played_ms, first_ms}.

Measured on the board (fw 0.2.x + voice, against a test bridge on the LAN):

| | |
|---|---|
| Capture | 16 kHz mono PCM16, 40 ms frames, average arrival gap 39.9 ms (max 131–145 ms Wi-Fi jitter), 0 drops, 0 I2S RX overflows, no all-zero 20 ms windows over 5 s captures; first frame 146 ms after start (100 ms settling + one frame) |
| Levels | quiet room: each raw channel about -72 dBFS, output about -63 dBFS; nearby speech: -24 to -32 dBFS RMS, peaks to -3 dBFS, no clipping |
| Playback | 3.8 s TTS paced by the bridge: 0 underruns, 0 DMA underflows, started 33 ms after `audio.start` (200 ms jitter buffer + 64 ms DMA). 9.3 s clip sent as one burst: back-pressure, 0 overflow, all played |
| Internal RAM | audio init 6.5 KB (RX DMA added, task stack moved to PSRAM); static RAM about 2.4 KB more (voice model and UI). Free with a bridge connected: about 36 KB idle, 32 KB while recording (minimum 29 KB), 34 KB while playing |

**Pick-up wake.** The QMI8658 accelerometer runs alone at 31 Hz, and an LVGL timer polls it at
25 Hz. A wake fires when the gravity vector tilts more than 28° from its rest direction for about 120 ms. The rest
direction only adapts while the device is still, which ignores taps, typing and desk vibrations. Wakes are at
most one per 3 s and call `pebble_app_on_wake(PEBBLE_WAKE_PICKUP)` on the LVGL thread.

**Waveshare power controls**
- Press PWR while the screen is lit to lock it immediately. Touch, pickup and incoming alerts leave
  the screen dark. The bridge stays connected and sound follows your usual notification settings.
- Press PWR with the screen off to wake it. Holding BOOT also unlocks it for push-to-talk.
- Hold PWR for about six seconds for hardware power-off. The bridge disconnects. Use PWR to start
  the board again. The AXP2101 handles the long hold even when the screen is locked.

**Battery profile.** When running on a detected battery, brightness is capped at 35%, and enabled
idle dim and screen-off timers are capped at 20 and 60 seconds respectively. Shorter timers, lower
brightness, quiet hours and disabled timers are respected. Plugging in restores the configured
settings after the next power reading. An unattended approval can still keep the display dimmed
until you explicitly lock it.

**Panel power.** Brightness 0 sends DISPOFF and SLPIN to the CO5300; waking sends SLPOUT and DISPON and redraws
the screen (about 10 ms). The driver's `disp_sleep()` is not used, because it enters deep standby, which needs a
reset plus the 1.2 s init sequence to leave. The touch controller stays powered, so a tap still wakes the device.

**Light sleep (`CONFIG_PEBBLE_LIGHT_SLEEP`, default off).** When it is on, the panel-off state releases two PM
locks, so the CPU scales to 80 MHz and enters automatic light sleep (tickless idle). Wi-Fi stays in modem sleep,
and the touch INT is a GPIO wake source. Panel on, or an OTA in progress, holds full speed. Measured on the board:
the WebSocket stayed connected (pong RTT 50–310 ms), and a `notify` woke the panel within about 200 ms. It is off
by default because it costs about 38 KB of internal RAM: with the bridge connected, free heap is about 20 KB with
light sleep and about 44 KB without it. Most of the extra cost appears during board init, and its cause has
not been isolated yet. The AXP2101 has no current ADC, so the saving could not be measured on the device. To try it:
`idf.py -B build-ls "-DSDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.ws_amoled_175c;ls.defaults" build`
with an `ls.defaults` containing `CONFIG_PEBBLE_LIGHT_SLEEP=y`, `CONFIG_ESP_SLEEP_GPIO_RESET_WORKAROUND=n` and
`CONFIG_PM_SLP_DISABLE_GPIO=n`. The last two keep the panel, PA and touch pins driven during sleep.

**Time.** SNTP (`pool.ntp.org`) and the bridge's `hello`/`ping` `now` both set the UTC system clock, and
`hal->epoch_s()` returns UTC. The firmware never sets `TZ`. The app applies `utc_offset` itself.

## Bridge connection (transport v2)

The device connects to `wss://<bridge>:8787/device` (the path comes from the mDNS TXT `path`) with TLS 1.2,
cipher `ECDHE-PSK-CHACHA20-POLY1305` only, no certificate and no resumption. The PSK identity is the
enrolled `device_id` (hex) and the PSK is `k_link`; there is no Authorization header. It finds the bridge
through the mDNS service `_agentpebble._tcp`, or uses the configured `host:port`. Nothing from the bridge
reaches the app core until the bridge `hello` carries the enrolled `bridge_id`; any other `bridge_id` closes
the session. The device `hello` adds `device_id`, `gen` and `"tv":2`.

It answers `ping` with `pong`, sends `status` every 60 s, and forwards warning and error log lines as `log`
frames (at most 5 in a burst, then 1 every 2 s). If no frame arrives for 45 s, it reconnects with backoff
(1, 2, 4 … 30 s). A failed TLS handshake or WS upgrade (wrong or revoked key) looks like an alert or a reset;
after 3 in a row with an unchanged config the screen shows "re-pair" and the device retries every 60 s. A
device that is not enrolled shows "pair over USB". mbedTLS allocates in PSRAM with dynamic buffers
(`docs/research/tls-psk-spike.md`).

### Test server (no bridge needed)

`tools/ws_test_server.mjs` speaks the v1 bearer transport and no longer matches the firmware. For v2, run the
bridge itself, or the spike's TLS-PSK server described in `docs/research/tls-psk-spike.md`.

## Recovery

- **Lost or changed keys, "re-pair" on screen:** run `pebble enroll` again over USB. The bridge stages a higher
  `gen`; the device commits it and the bridge promotes it after `PEBBLE_OK`.
- **Image never confirmed:** a healthy image without a v2 session stays `pending_verify`; `pebble.confirm` over
  USB confirms it, or a reboot returns to the previous slot.
- **Wrong signing key, downgrade on a release build, or a v1 image after rollback:** install over USB
  (`idf.py flash`). A rollback into a v1 image is a legacy state (R1): it needs the v1 token, which enrollment
  erased, so re-flash the current firmware and enroll.
- **Physical loss:** NVS is not encrypted (R10). Revoke the device on the bridge and rotate the Wi-Fi password.

### Restore the factory firmware

Make a full backup before you flash the board for the first time:

```sh
python -m esptool --chip esp32s3 -p <port> read-flash 0 ALL factory-backup.bin   # 32 MB, a few minutes
```

To restore it:

```sh
python -m esptool --chip esp32s3 -p <port> write-flash 0 factory-backup.bin
```

(With esptool < 4.8 the commands are spelled `read_flash` and `write_flash`.) Keep the backup outside the repo.

## Partitions (32 MB)

| Name | Offset | Size | Notes |
|---|---|---|---|
| nvs | 0x9000 | 24 KB | config (namespace `pebble`) and app settings (namespace `app`) |
| otadata | 0xF000 | 8 KB | |
| phy_init | 0x11000 | 4 KB | |
| factory | 0x20000 | 3 MB | what `idf.py flash` writes |
| ota_0, ota_1 | 0x320000, 0x920000 | 6 MB each | OTA targets |
| coredump | 0xF20000 | 256 KB | reserved; core dumps are off (crash reports use RTC memory, see above) |
| assets | 0xF60000 | ~16.6 MB | LittleFS subtype; crosses 16 MB |

All app slots are below 16 MB, because cache-mapping quad flash above 16 MB needs an experimental IDF option.
`assets` is only accessed through `esp_partition_*` and `esp_flash`, which use 4-byte addressing on this GD
chip. `pebble.selftest` checks reads and writes above 16 MB.

## Adding a board

1. Create `components/board_<id>/` and implement `include/pebble_board.h`: `pebble_board_init()`,
   `pebble_board_lvgl_init()`, `pebble_board_fill_hal()` and `pebble_board_set_button_cb()`. Depend on the
   board's BSP or drivers in its `idf_component.yml`. The ws_amoled_175c component shows the pattern:
   even-aligned flushes if the panel needs them, DMA draw buffers, flush-ready from the DMA callback, and
   PMU polling.
2. Add `sdkconfig.defaults.<id>` (flash size and mode, PSRAM mode, `CONFIG_PARTITION_TABLE_CUSTOM_FILENAME`)
   and `partitions/<id>.csv`.
3. Build it in its own build directory: `idf.py -B build-<id> -DPEBBLE_BOARD=<id> build`. Only the selected
   `board_*` component, and so only its BSP, is part of the build.
4. Set `info.shape` and the resolution in `pebble_board_fill_hal()`. The app core picks the round or rect layout
   from them.

## Performance and memory (ws_amoled_175c)

- Two 466x32 RGB565 draw buffers in internal DMA RAM. Partial render mode with an even-alignment rounder. The
  flush waits on a semaphore released by the SPI DMA-done interrupt (LVGL's default wait busy-spins). Two
  LVGL software draw units (both cores). QSPI at 40 MHz.
- LVGL's heap is in PSRAM (`LV_STDLIB_CUSTOM`, see `main/pebble_lv_mem.c` and the `ESP_PLATFORM` block in
  `config/lv_conf.h`), because small LVGL allocations would otherwise use up internal RAM. Code and rodata run from
  PSRAM (`CONFIG_SPIRAM_XIP_FROM_PSRAM`). Wi-Fi code is kept out of IRAM, and its static buffers are trimmed.
- `pebble.bench` (or `/debug {"op":"bench"}` in the developer profile) measures full-screen and 120x120
  redraw rates through the normal LVGL task. Rates are capped at about 66 fps by `LV_DEF_REFR_PERIOD`.
  `/info` reports `frames` and `render_ms` (totals since boot); sample it twice for the live frame rate.
- The app core's model and decode scratch (`PA_EXT_BSS`, about 40 KB) are in PSRAM
  (`CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY`). Static internal RAM (DIRAM) is 122 KB with transport v2,
  against 180 KB for the TLS spike image.
