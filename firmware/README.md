# AgentPebble firmware

ESP-IDF project for the AgentPebble device. The first board is the **Waveshare ESP32-S3-Touch-AMOLED-1.75C**
(ESP32-S3R8 with 8 MB octal PSRAM, 32 MB quad flash, a CO5300 466x466 QSPI AMOLED, a CST9217 touch controller
and an AXP2101 PMU).

```
firmware/
  CMakeLists.txt                  project "agentpebble" -> build/agentpebble.bin; board selection
  sdkconfig.defaults              common settings (PSRAM, 240 MHz, -O2, rollback, console, memory budget)
  sdkconfig.defaults.<board>      per-board settings (flash, PSRAM mode, partition table)
  partitions/<board>.csv
  config/lv_conf.h                the one LVGL config shared with the simulator
  main/                           platform: LVGL task, NVS config, USB console, Wi-Fi/SNTP/mDNS,
                                  bridge WebSocket client, device HTTP API (info/OTA/reboot)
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

```sh
cd firmware
idf.py build                                   # -> build/agentpebble.bin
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
bridge as `log` frames, and `GET /info` reports health.

If the board stops answering on USB (esptool says "No serial data received"), hold BOOT while you replug USB.
That forces ROM download mode, and you can then flash with `--before no_reset`.

## USB console commands

These follow the line protocol in `docs/provisioning.md`. Each reply is one line, `PEBBLE_OK <json>` or
`PEBBLE_ERR <message>`, and replies are interleaved with the log output.

| Command | Effect |
|---|---|
| `pebble.info` | Device id, board, firmware, Wi-Fi state, IP, bridge setting, provisioned |
| `pebble.provision {"wifi_ssid":"…","wifi_pass":"…","token":"<64 hex>","bridge":"auto"}` | Stores the settings in NVS and restarts Wi-Fi and the bridge connection. Fields you leave out keep their value. `bridge` is `auto` (mDNS) or `host:port` |
| `pebble.forget` | Erases the Wi-Fi settings and the token |
| `pebble.reboot` | Restarts the device |
| `pebble.ble` | Starts BLE provisioning (reboots into it; see below) |
| `pebble.bench` | Development: full-screen and 120x120 redraw rate |
| `pebble.selftest` | Development: write/read test of the flash above 16 MB (the `assets` partition) |

The Wi-Fi password and the token are never echoed or logged. The normal way to provision is the bridge CLI:

```sh
cd bridge && npx tsx bin/pebble provision --port /dev/cu.usbmodem101
```

## Device HTTP API and OTA

Once the device has Wi-Fi, it serves port 80 as `pebble-xxxx.local` (it also advertises `_agentpebble-dev._tcp`).
Every request needs `Authorization: Bearer <device token>`.

Run these from the repo root. Keep the token in a file outside the repo (mode 0600), and never paste it on a
command line that ends up in shell history:

```sh
DEV=http://pebble-xxxx.local                 # or the device IP (faster than .local lookups on macOS)
AUTH="Authorization: Bearer $(cat /path/outside/repo/device-token)"

curl -H "$AUTH" $DEV/info                     # health: partition, image_state, heap, psram, rssi, power, frames, render_ms,
                                              # pm, pmu, audio, imu, heap_boot, coredump, crash (this boot's report)
curl -H "$AUTH" --data-binary @firmware/build/agentpebble.bin $DEV/ota
curl -H "$AUTH" -X POST $DEV/reboot
curl -H "$AUTH" $DEV/bench                    # development: redraw benchmark (takes ~9 s)
curl -H "$AUTH" -X POST $DEV/provision/ble    # reboot into BLE provisioning (see below)
```

The full OTA loop is `idf.py build`, then the `curl ... /ota` above. While the running image is still
`pending_verify` (no bridge `hello` yet and under 60 s of uptime), `POST /ota` fails with
`ESP_ERR_OTA_ROLLBACK_INVALID_STATE`, so wait for `valid` between back-to-back updates. The device replies when the image is
written, reboots, and answers `GET /info` again about 7 s later. Check `"fw"`, `"partition"` and
`"image_state"` (first `pending_verify`, then `valid`).

You can also run `bridge/bin/pebble ota <host>`. `POST /ota` checks that the image is an `agentpebble` app,
erases the image size in the next OTA slot (`ota_0` or `ota_1`), streams the image into it, and lets
`esp_ota_end` verify the image and its SHA-256. It then switches the boot slot, replies
`{"ok":true,"partition":…,"bytes":…,"ms":…}` and reboots. During the upload the screen shows progress.

**Rollback:** a new image boots as `pending_verify` (shown as `image_state` in `GET /info`). It marks itself
valid after the bridge `hello`, or after 60 s of uptime. If it crashes or resets before then, the bootloader
returns to the previous image. To test this, build an image that aborts 5 s after boot and OTA it. The
device should come back on the previous version:

```sh
idf.py -B build-rb -DPEBBLE_ROLLBACK_TEST=1 -DPROJECT_VER=0.0.0-rollbacktest build
curl -H "$AUTH" --data-binary @build-rb/agentpebble.bin $DEV/ota   # then GET /info: old fw, image_state valid
``` Anti-rollback, secure boot and flash encryption are **off** and must stay off on
development boards, because they burn eFuses irreversibly.

## BLE provisioning

`main/pebble_ble_prov.c` implements the BLE flow in `docs/provisioning.md` with `espressif/network_provisioning`
(NimBLE, security 1, a random 6-digit PIN on the screen, and the custom endpoint `pebble-token`). It runs
automatically when no SSID is stored, and on demand through `POST /provision/ble` or `pebble.ble`. It stops
after success, or after 10 minutes.

**RAM.** BLE only exists in a provisioning boot. On every other boot, `pebble_ble_prov_boot()` calls
`esp_bt_mem_release(ESP_BT_MODE_BTDM)` right after the config loads. That is irreversible until reset, which is
why an on-demand request sets an RTC flag and reboots. After a session, `network_prov_mgr_deinit()` stops NimBLE
and the controller, and the BT RAM is released too. The bridge WebSocket waits while BLE is up: both together
would not fit in internal RAM. `sdkconfig.defaults` keeps NimBLE lean (one connection, peripheral only, host
memory in PSRAM, controller code out of IRAM with `CONFIG_BT_CTRL_RUN_IN_FLASH_ONLY`).

Measured on ws_amoled_175c (internal free bytes, `GET /info` `heap` and `ble.heap`):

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
Bluetooth permission for the terminal app. Read the PIN from the screen, or from `GET /info` (`ble.pin`):

```sh
curl -H "$AUTH" -X POST $DEV/provision/ble            # or let a device without Wi-Fi start by itself
python $IDF_PATH/tools/esp_prov/esp_prov.py --transport ble --service_name PROV_pebble-xxxx \
    --sec_ver 1                                       # prompts for the PIN; scans, then prompts for SSID and password
```

`esp_prov.py` only knows the standard endpoints, plus `custom-data`. `tools/ble_prov.py` reuses its modules
and also calls `pebble-token`. It reads the PIN from `GET /info`, so it needs the device token, and it takes all
secrets from files. Run it from the repo root:

```sh
export IDF_PATH=~/esp/esp-idf PEBBLE_DEV=<device ip> PEBBLE_TOKEN_FILE=/path/outside/repo/device-token
python firmware/tools/ble_prov.py --trigger --checks       # session + pebble-token (resends the same token and bridge)
PEBBLE_WIFI_ENV=/path/outside/repo/wifi.env \
    python firmware/tools/ble_prov.py --trigger --wifi     # also Wi-Fi (WIFI_SSID=/WIFI_PASS= lines), then waits for the bridge
```

Without `--wifi`, the session stays open until the 10-minute timeout. The Espressif **ESP BLE Provisioning** app
(iOS and Android) works too: choose BLE, pick `PROV_pebble-xxxx`, and enter the PIN. It sets Wi-Fi only.

The screen shows provisioning as the app state `PEBBLE_CONN_PROVISIONING`, with the detail
`"PROV_pebble-xxxx 123456"`. `hal->start_provisioning` (for example, a long-press gesture in the app) takes the
same on-demand path as `POST /provision/ble`. At boot and after every session, the firmware erases the copy of
the credentials that the provisioning manager writes into the Wi-Fi driver's own NVS.

## Development endpoints (`CONFIG_PEBBLE_DEBUG_ENDPOINTS`)

`CONFIG_PEBBLE_DEBUG_ENDPOINTS` (menu "AgentPebble", **default on for now**) adds these endpoints. They need the
same bearer token as every other endpoint. Turn the option off for release builds
(`CONFIG_PEBBLE_DEBUG_ENDPOINTS=n` in `sdkconfig.defaults`).

```sh
curl -H "$AUTH" -X POST "$DEV/debug/crash?kind=panic"       # or abort | wdt (interrupt watchdog); the device reboots
curl -H "$AUTH" -X POST "$DEV/debug/sound?cue=done"         # or attention | error
curl -H "$AUTH" -X POST "$DEV/debug/wake"                   # the call a pick-up makes: pebble_app_on_wake(PICKUP)
curl -H "$AUTH" "$DEV/debug/kv?key=volume"                  # read an app setting (NVS namespace "app")
curl -H "$AUTH" -X POST "$DEV/debug/kv?key=volume&value=40" # write one (the bridge `settings` frame normally does this)
curl -H "$AUTH" -X POST "$DEV/debug/reg?dev=imu&reg=0x08"   # read (and with &val=0x01 write) a QMI8658 register
curl -H "$AUTH" -X POST "$DEV/debug/ptt?ms=5000"            # push-to-talk for 5 s (blocks); or ?state=down / ?state=up
curl -H "$AUTH" -X POST "$DEV/debug/bridge?value=192.168.1.20:8797"  # use another bridge (persisted); restore with value=auto
```

`/debug/ptt` calls `pebble_app_on_ptt()`, so it runs the whole app path (voice.start, mic, voice.end, the UI) for the
current screen. It needs a bridge whose `hello` advertises `voice`.

## Board features (ws_amoled_175c)

`GET /info` adds `pm` (panel on/off, total panel-off time), `pmu` (VBAT, VBUS and VSYS in mV, PWR-key registers),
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
`hello`. A brownout frame has no PC. `GET /info` shows the frame as `crash` (with `sent`). Decode addresses with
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

**PWR key.** A short press is latched by the AXP2101 and polled every 100 ms. It calls `pebble_app_on_button()`
and sends a `log` frame with tag `button` to the bridge. A long press (6 s, the AXP2101 OTP default; the
firmware never writes these registers) powers the device off, as on the factory firmware.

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

## Bridge connection

The device connects to `ws://<bridge>:8787/device` (the path comes from the mDNS TXT `path`) with its bearer
token. It finds the bridge through the mDNS service `_agentpebble._tcp`, or uses the configured `host:port`.
It sends `hello` on connect, answers `ping` with `pong`, sends `status` every 60 s, and forwards warning and
error log lines as `log` frames (at most 5 in a burst, then 1 every 2 s). If no frame arrives for 45 s, it
reconnects with backoff (1, 2, 4 … 30 s). A 401 shows "re-pair" on the screen, and the device retries every
60 s. Frames up to 32 KiB are reassembled before the app core sees them, under the LVGL lock. The app core
produces `hello`, `pong`, `status`, `ack` and `focus` itself. The platform adds only the rate-limited `log`
frames, the clock from `hello`/`ping`, and the rollback handshake.

### Test server (no bridge needed)

`tools/ws_test_server.mjs` accepts the device with a bearer token, sends `hello` and a `state` with invented
tasks, pings every 15 s, and prints every frame the device sends. Run it from the repo root (it reuses
`bridge/node_modules`, so run `cd bridge && npm install` once):

```sh
node firmware/tools/ws_test_server.mjs --token-file /path/outside/repo/device-token --tasks 3 [--attention]
dns-sd -R pebbletest _agentpebble._tcp local 8787 v=1 path=/device    # macOS: advertise it for bridge "auto"
```

A wrong token shows `REJECTED (401)`. The device then shows "re-pair" and retries every 60 s.

## Restore the factory firmware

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
- `GET /bench` (or `pebble.bench`) measures full-screen and 120x120 redraw rates through the normal LVGL
  task. Rates are capped at about 66 fps by `LV_DEF_REFR_PERIOD`. `GET /info` reports `frames` and `render_ms`
  (totals since boot). Sample them twice to get the live frame rate and the render cost per frame:

```sh
for i in 1 2; do curl -s -H "$AUTH" $DEV/info | grep -o '"frames":[0-9]*,"render_ms":[0-9]*'; sleep 5; done
```
