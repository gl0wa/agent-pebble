# AgentPebble hardware and firmware research

Status: research notes, November 2026. Target board: **Waveshare ESP32-S3-Touch-AMOLED-1.75C**.
Later targets: M5Stack CoreS3 SE and M5Stack Core2.
Items marked **(verify)** were inferred or could not be confirmed from a primary source and should
be checked on hardware.

Primary sources:

- BSP component `waveshare/esp32_s3_touch_amoled_1_75c` 3.0.0 (the only published version):
  https://components.espressif.com/components/waveshare/esp32_s3_touch_amoled_1_75c ,
  source https://github.com/waveshareteam/Waveshare-ESP32-components/tree/master/bsp/esp32_s3_touch_amoled_1_75c
- Schematic: https://github.com/waveshareteam/ESP32-S3-Touch-AMOLED-1.75C/raw/main/hardware/schematic/ESP32-S3-Touch-AMOLED-1.75C-schematic.pdf
- Board docs: https://docs.waveshare.com/ESP32-S3-Touch-AMOLED-1.75C (resources: `/Resources-And-Documents`)
- Product page: https://www.waveshare.com/esp32-s3-touch-amoled-1.75c.htm
- Demo repo (Arduino and ESP-IDF, incl. LVGL 9 and esp-brookesia): https://github.com/waveshareteam/ESP32-S3-Touch-AMOLED-1.75C
- Datasheets: QMI8658 https://files.waveshare.com/wiki/common/QMI8658C.pdf ,
  AXP2101 https://files.waveshare.com/wiki/common/X-power-AXP2101_SWcharge_V1.0.pdf ,
  ES8311 https://files.waveshare.com/wiki/common/ES8311.DS.pdf

---

## 1. Board specification

| Block | Part / detail |
|---|---|
| SoC | ESP32-S3R8 (QFN56), dual-core LX7 at 240 MHz, 512 KB SRAM, 8 MB **octal** PSRAM in package (the Waveshare IDF demos set `CONFIG_SPIRAM_MODE_OCT=y`, 80 MHz) |
| Flash | 32 MB quad NOR (GigaDevice, JEDEC c8/4019). The non-C 1.75 board has 16 MB. Above 16 MB, see section 5 |
| Display | 1.75" round AMOLED, 466x466, 16.7 M colours, **CO5300** driver IC, **QSPI** (4 data lines) on SPI2. There is no backlight: brightness is DCS command `0x51` (0..255). The panel RAM is wider than the visible area: the BSP sets a column gap of 6 (`esp_lcd_panel_set_gap(panel, 0x06, 0)`, CASET 6..471) |
| Display TE | Tearing-effect output wired to **GPIO13** (schematic). The BSP init sends `0x35 0x00` (TE on) but **does not use the TE pin** |
| Touch | **CST9217** capacitive, I2C address 0x5A, driver `waveshare/esp_lcd_touch_cst9217` 2.0.0. The BSP default touch flags are `mirror_x=1, mirror_y=1` |
| PMU | **X-Powers AXP2101**, I2C 0x34: charger, fuel gauge (battery %, voltages), DCDC/ALDO/BLDO rails. `PWROK` drives the ESP `CHIP_PU`. `AXP_IRQ` is only pulled up to VCC-RTC and **not routed to an ESP GPIO** (schematic, verify) |
| Battery | 3.7 V Li-po on an MX1.25 2-pin header. SKU 33691 ships with a battery, SKU 33692 without. Capacity: see the product page |
| IMU | **QMI8658** 6-axis (accelerometer and gyroscope), I2C 0x6B, INT1 on **GPIO21**, INT2 not routed. Note: the pin table on schematic page 1 lists QMI_INT1 on the GPIO38 row, but the net label on the IMU block says GPIO21. Trust GPIO21 (verify) |
| RTC | **None** as a separate chip (the non-C 1.75 has a PCF85063). Use SNTP plus the bridge's time. AXP2101 VBACKUP/RTCLDO keep only the PMU domain alive |
| Audio out | **ES8311** codec (I2C 0x18) into an **NS4150B** class-D amplifier, amp enable on **GPIO46** (`PA_CTRL`), onboard speaker or speaker pads |
| Audio in | **ES7210** 4-channel ADC (I2C 0x40, `ES7210_CODEC_DEFAULT_ADDR`), **2 MEMS mics** plus an AEC loopback from the DAC output |
| SD card | **None** on the C variant (the non-C has a TF slot) |
| Buttons | **BOOT** = GPIO0 (strapping pin, active low, 10k pull-up). **PWR** = AXP2101 `PWRON` (short press on, long press off), mirrored to **GPIO3** (`SYS_OUT`) through a BSS138. GPIO3 has a 10k pull-up and the FET pulls it low while PWRON is high, so a press should read **high** (verify polarity) |
| Vibration motor | **None** |
| Antenna | Onboard PCB antenna, no IPEX connector (product page: "onboard antenna") |
| USB | USB-C to the native USB-Serial/JTAG (GPIO19/20). No separate UART bridge. U0TXD/U0RXD (43/44) are on pads |
| Expansion | GPIO pads: 17, 18, 39, 40, 41, 42, 43, 44, plus I2C 14/15 |

### Pin map

Sources: BSP header `include/bsp/esp32_s3_touch_amoled_1_75c.h` (v3.0.0) and the schematic GPIO table and net labels.

| GPIO | Function | Source |
|---|---|---|
| 0 | BOOT button (strapping) | schematic |
| 1 | LCD_RESET | BSP `BSP_LCD_RST` |
| 2 | TP_RESET | BSP `BSP_LCD_TOUCH_RST` |
| 3 | SYS_OUT = PWR key sense (via BSS138) | schematic |
| 4 / 5 / 6 / 7 | QSPI SIO0..SIO3 (LCD D0..D3) | BSP `BSP_LCD_DATA0..3` |
| 8 | I2S DSDIN (ESP → ES8311 DAC data) | BSP `BSP_I2S_DOUT` |
| 9 | I2S SCLK (BCLK) | BSP `BSP_I2S_SCLK` |
| 10 | I2S ASDOUT (ES7210 → ESP) | BSP `BSP_I2S_DSIN` |
| 11 | TP_INT (touch interrupt) | BSP `BSP_LCD_TOUCH_INT` |
| 12 | LCD_CS | BSP `BSP_LCD_CS` |
| 13 | LCD_TE (tearing effect) | schematic (unused by the BSP) |
| 14 | I2C SCL (touch, PMU, IMU, codecs) | BSP `BSP_I2C_SCL` |
| 15 | I2C SDA | BSP `BSP_I2C_SDA` |
| 16 | I2S MCLK | BSP `BSP_I2S_MCLK` |
| 17, 18 | free (pads) | schematic |
| 19 / 20 | USB D- / D+ | schematic |
| 21 | QMI8658 INT1 | schematic net label |
| 38 | QSPI SCLK (LCD PCLK) | BSP `BSP_LCD_PCLK` |
| 39, 40, 41, 42 | free (pads) | schematic |
| 43 / 44 | U0TXD / U0RXD (pads) | schematic |
| 45 | I2S LRCK (WS) | BSP `BSP_I2S_LCLK` |
| 46 | PA_CTRL (speaker amp enable, strapping pin) | BSP `BSP_POWER_AMP_IO` |

I2C bus (I2C_NUM_1 by default in the BSP Kconfig, 400 kHz): AXP2101 0x34, CST9217 0x5A, QMI8658 0x6B,
ES8311 0x18, ES7210 0x40.

The GPIOs used for buttons and interrupts (0, 3, 11, 21) are all RTC-capable on the S3, so all of them can
wake from deep or light sleep.

### Power and sleep notes

- Waveshare publishes no current figures. Rough budget, to be measured: S3 with Wi-Fi active is about 80 to 120 mA
  (peaks over 300 mA during TX). Modem sleep with DTIM is about 20 to 40 mA. AMOLED draw scales with lit pixels
  and brightness, roughly 20 mA for a mostly black UI and over 100 mA for a full white screen. **Design dark UIs.**
- AMOLED **burn-in** is the real risk for an ambient device that shows a static UI for hours. Use dark themes,
  shift static elements by a few pixels every few minutes, auto-dim with `0x51`, and switch the display off
  (`0x28`, then sleep-in `0x10`) after idle. Wake on touch INT (GPIO11), on IMU motion or tap (GPIO21, e.g.
  "pick up to wake"), or on the PWR key (GPIO3).
- To keep the WebSocket alive while idle, use Wi-Fi modem sleep (`WIFI_PS_MIN_MODEM`) with `CONFIG_PM_ENABLE`
  and tickless idle, which allows automatic light sleep. `esp_lvgl_adapter` has an auto-sleep PAUSE mode with
  touch wake. Deep sleep drops Wi-Fi, so use it only for "battery low / overnight".
- AXP2101 drivers: `XPowersLib` (Arduino and IDF, https://github.com/lewisxhe/XPowersLib), the Waveshare IDF
  example `examples/esp-idf/01_AXP2101`, or a third-party registry component (`kevincoooool/pmic_axp2101`).
  The factory firmware leaves the rails on. Do not change ALDO/BLDO voltages without the schematic, because
  they feed the LCD, codecs and touch.

---

## 2. BSP usability with ESP-IDF 5.5 and LVGL 9

**BSP 3.0.0 manifest:** `idf >=5.5`, `lvgl/lvgl >=8,<10`, `espressif/esp_lvgl_adapter ~0.6` (public),
`esp_lcd_co5300 *` (2.2.0 resolved), `waveshare/esp_lcd_touch_cst9217 *` (2.0.0),
`esp_codec_dev ~1.5`, `esp_lcd_panel_io_additions ^1`. Licence Apache-2.0, which is compatible with
MIT if you keep the notices. The Waveshare LVGL 9 demo pins `lvgl/lvgl: "9.5.0"`.

Findings from reading the source:

- It uses **`esp_lvgl_adapter`** (esp-iot-solution), **not `esp_lvgl_port`**. The M5Stack BSPs in `esp-bsp`
  use `esp_lvgl_port ^2`. Combining both glue layers in one build is possible but wasteful.
- Display registration: `ESP_LV_ADAPTER_PANEL_IF_OTHER`, `buffer_height = 50`, `use_psram = true`,
  `require_double_buffer = true`, tear mode `NONE`. That is two 466x50 RGB565 stripes (about 46.6 KB each)
  in **PSRAM**.
- QSPI `pclk_hz = 40 MHz` (the `CO5300_PANEL_IO_QSPI_CONFIG` default), `max_transfer_sz` = a full frame, and
  `trans_queue_depth = 10`.
- **The rounder is already handled** for LVGL 9: the BSP registers an `LV_EVENT_INVALIDATE_AREA` callback that
  rounds x1/y1 down to even and x2/y2 up to odd, so areas have even width, height and start. This is the CO5300
  requirement; without it you get shifted or garbled partial updates. LVGL 8 uses `rounder_cb`.
- Rotation is done through MADCTL (`0x36`). The adapter does no software rotation for QSPI panels. Touch
  mapping has to be adjusted separately.
- Kconfig quirk: the source references `CONFIG_BSP_DISPLAY_BRIGHTNESS_LEDC_CH`, `..._LVGL_TICK` and
  `..._LVGL_BUF_HEIGHT`, which the BSP Kconfig does not define. They are only used in unused macros and compile
  today, but they could break.
- `BSP_CAPS_IMU 0` and `BSP_CAPS_SDCARD 0`: the BSP does not drive the IMU or the PMU. Add QMI8658 and AXP2101
  drivers yourself.
- The registry has only one version (3.0.0). Waveshare publishes rarely, so **pin exact versions** and commit
  `dependencies.lock`.

**Verdict:** usable as-is for bring-up (`bsp_display_start()` gives a working LVGL 9 display with touch).
For the product, use the BSP's **hardware-level functions** (`bsp_i2c_init`, `bsp_display_new`,
`bsp_touch_new`, `bsp_audio_*`) and own the LVGL glue in a small `board` component. That gives control
of buffers, TE, rotation and sleep, and the same glue works on the M5 boards. If the BSP's dependency on
the adapter becomes a nuisance, vendor the roughly 250 relevant lines (Apache-2.0) into
`components/board_ws_amoled175c/`.

### Recommended LVGL 9 settings (466x466 RGB565, 8 MB PSRAM)

- `LV_COLOR_DEPTH 16`. CO5300 over SPI expects big-endian RGB565: call `lv_draw_sw_rgb565_swap()` in
  `flush_cb`, or render as `LV_COLOR_FORMAT_RGB565_SWAPPED` (supported in 9.x,
  `LV_DRAW_SW_SUPPORT_RGB565_SWAPPED`).
- `LV_DISPLAY_RENDER_MODE_PARTIAL`, **two draw buffers in internal DMA-capable RAM**
  (`heap_caps_malloc(..., MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)`), 466 x 40..64 lines (37 to 60 KB each).
  Rendering into internal SRAM is noticeably faster than into PSRAM. Start with 466x48 and benchmark against
  the BSP's PSRAM stripes and against full-frame PSRAM double buffers (2 x 434 KB). Keep BLE off when you need
  the internal RAM.
- Always keep the even-alignment rounder (`LV_EVENT_INVALIDATE_AREA`).
- `CONFIG_LV_OS_FREERTOS=y`, `CONFIG_LV_DRAW_SW_DRAW_UNIT_CNT=2` (both cores render),
  `CONFIG_LV_DEF_REFR_PERIOD=15`, `CONFIG_FREERTOS_HZ=1000`, `CONFIG_COMPILER_OPTIMIZATION_PERF=y`,
  `CONFIG_LV_ATTRIBUTE_FAST_MEM_USE_IRAM=y`, `CONFIG_LV_OBJ_STYLE_CACHE=y`, `LV_USE_CLIB_*` (as in the Waveshare
  demo `sdkconfig.defaults`). Also set `CONFIG_SPIRAM_XIP_FROM_PSRAM=y`, a 32 KB I-cache and 64 KB D-cache with
  64 B lines, and an 80 MHz octal PSRAM.
- Tearing: wire **TE (GPIO13)**. Use `esp_lvgl_adapter` `TEAR_AVOID_MODE_TE_SYNC` with
  `ESP_LV_ADAPTER_DISPLAY_PROFILE_SPI_WITH_PSRAM_TE_DEFAULT_CONFIG`, or in your own glue wait on a TE GPIO
  interrupt before starting a full-screen flush. Small partial updates are usually fine without TE.
- Achievable FPS (estimate, measure with `LV_USE_SYSMON`/perf monitor): at 40 MHz QSPI the bus does about
  20 MB/s, so a full 466x466x2 = 434 KB frame takes about 22 ms (at most 45 fps for transfer alone). Expect
  **25 to 30 fps for full-screen animations** and **50 to 60 fps for small animated regions** (rings, dots,
  counters). The CO5300 may run at 60 to 80 MHz, but test signal integrity before relying on it. A forum
  report says a 3rd draw buffer on a 466x466 CO5300 caused a green screen and WDT, so stay with two
  (https://forum.lvgl.io/t/lv-display-set-3rd-draw-buffer/21520).
- Animation guidance: animate opacity, position and arc angles of small objects. Avoid full-screen gradients,
  blur and shadows every frame. Pre-render static backgrounds to an `lv_image`. Avoid Lottie/ThorVG at 466x466
  except for short splash moments. Use `lv_anim_timeline` for choreography. Generate bitmap fonts with
  `lv_font_conv` and keep the sizes few. FreeType or Tiny TTF from PSRAM is an option for many sizes.

---

## 3. Firmware framework

| Option | Dev speed | UI / animation | OTA | CoreS3 SE / Core2 | AI-agent fit |
|---|---|---|---|---|---|
| **ESP-IDF 5.5 + LVGL 9 (C)** | Medium. Slower than Arduino at first, fast once scaffolded | Best: full LVGL 9, both cores, DMA, TE | Native (`esp_ota_*`, `esp_https_ota`, rollback, signed apps) | Official esp-bsp BSPs `espressif/m5stack_core_s3` and `espressif/m5stack_core_2` (LVGL 9 via `esp_lvgl_port`). Also `m5dial` (round, 240x240) | Excellent: `idf.py` CLI, deterministic `dependencies.lock` + `sdkconfig.defaults`, host builds of UI/model code with CTest, pytest-embedded for HIL |
| Arduino (arduino-esp32 3.x) / PlatformIO | Fast to start | LVGL 9 works (Arduino_GFX has a CO5300 driver, used in the Waveshare Arduino demos) | ArduinoOTA / HTTPUpdate, simple | M5Unified/M5GFX are very good for M5 boards | Weaker: PlatformIO's official `espressif32` platform lagged behind Arduino 3.x (community `pioarduino` fork), library versions drift, less control of sdkconfig. Arduino can also run as an IDF component, which mixes the worst of both |
| ESPHome | Very fast for HA-style dashboards | YAML LVGL. `mipi_spi` has a built-in `WAVESHARE-ESP32-S3-TOUCH-AMOLED-1.75` model (non-C, https://devices.esphome.io/devices/waveshare-esp32-s3-touch-amoled-1.75). Custom animations and protocol are awkward | Excellent built-in | Good | Poor fit: product logic in YAML/lambdas, tied to the Home Assistant API rather than a custom WebSocket bridge |
| MicroPython + LVGL (`lvgl_micropython`) | Fast REPL iteration | LVGL 9 bindings, but QSPI/CO5300 support is unclear and community-maintained. GC pauses hurt animation smoothness | Manual (file push) | Possible | Mixed: easy edits, but builds of custom firmware are fragile and runtime is less deterministic |
| Rust (esp-idf-svc / esp-hal) + Slint | Slow (toolchain, bindings) | Slint looks good. Slint on MCUs needs git dependencies for `mcu-board-support`. **Licensing:** Slint is GPLv3, commercial, or royalty-free, and as far as I know the royalty-free licence excludes embedded, so this is a problem for an MIT device firmware (verify) | Via esp-idf-svc | CoreS3 is a Slint reference board | Good compile-time safety, but slow builds and small community for this display |
| Toit | Fast live reload, nice OTA (Jaguar) | No LVGL. Pixel-display library only, no comparable animation engine | Excellent | Limited drivers | Not suitable for a rich round UI |

**Recommendation: ESP-IDF 5.5 + LVGL 9.x in C** (C11, optionally C++ for the app layer only).

- It is the vendor-supported stack for all three boards. The Waveshare BSP, `esp_lcd_co5300` and the esp-bsp M5
  BSPs all target it. The factory firmware is IDF.
- It has the best rendering performance (DMA, PSRAM, dual-core draw units, TE) and a first-class OTA, rollback
  and signing story.
- LVGL is plain C, so the UI compiles unchanged on the desktop simulator (section 4). Agents get fast host
  build-test loops and deterministic screenshot tests.
- Pin versions: ESP-IDF v5.5.x and LVGL 9.5.x (the same tag on device and simulator), and commit
  `dependencies.lock`.

---

## 4. Desktop simulator and visual tests

Building blocks:

- `lvgl/lv_port_pc_vscode` (CMake + SDL2, macOS supported: `brew install sdl2 cmake`), active in Nov 2026:
  https://github.com/lvgl/lv_port_pc_vscode . The macOS docs are at https://docs.lvgl.io/9.5/integration/pc/macos.html .
  Use it as a reference, not as a fork. A small CMake project of your own is simpler.
- LVGL 9 SDL driver: `LV_USE_SDL 1`, `lv_sdl_window_create(466, 466)`, `lv_sdl_mouse_create()`.
- Headless: create a display with `lv_display_create()` and a `flush_cb` that copies into a framebuffer, and no SDL.
  Or use LVGL's test module: `LV_USE_TEST 1`, `LV_USE_TEST_SCREENSHOT_COMPARE 1`, `LV_USE_LODEPNG 1`,
  `lv_test_display_create()` and `lv_test_screenshot_compare("ref/x.png")`. In 9.5 that returns an enum. A
  missing reference is created automatically. https://docs.lvgl.io/9.5/debugging/test.html
- Web: `lvgl/lv_web_emscripten` (https://github.com/lvgl/lv_web_emscripten) shows the SDL2-on-Emscripten build.
  The same `sim/` CMake target can be built with `emcmake` later for a GitHub Pages demo.

Recommended layout (the UI and the model never include `esp_*` headers):

```
firmware/                      # ESP-IDF project
  main/                        # app_main: board init, net, ota, glue tasks
  components/
    pebble_model/              # pure C: state store, protocol decode (JSON/protobuf), reducers
    pebble_ui/                 # pure LVGL 9: screens, theme, animations; takes pebble_model + hal
    pebble_hal/                # hal.h: display metrics/shape, brightness, haptics(no-op), time, storage, log
    board_ws_amoled175c/       # implements hal.h + LVGL glue (rounder, TE, buffers) for the Waveshare board
    board_m5_cores3/           # later
    board_m5_core2/            # later
  sdkconfig.defaults           # common
  sdkconfig.defaults.ws_amoled175c, ...   # per board (section 6)
sim/
  CMakeLists.txt               # host build; LVGL from a git submodule at the SAME tag as the IDF component
  hal_sim.c                    # hal.h for desktop
  main_sdl.c                   # interactive: --board=round466|rect320x240, replays fixture streams
  main_headless.c              # renders scenarios -> PNG, no window (CI and agents)
tests/
  model/                       # unit tests (Unity or plain CTest) for the model and protocol
  scenarios/*.json             # bridge-message fixtures ("3 agents, 1 subagent, quota 80%")
  ref/<board>/<scenario>@<t_ms>.png   # golden screenshots
shared/lv_conf.h               # ONE lv_conf.h for sim and device
```

Notes:

- On the device, use the shared `lv_conf.h` by setting `CONFIG_LV_CONF_SKIP=n` and passing `-DLV_CONF_PATH=...`
  (LVGL's `lv_conf_internal.h` honours `LV_CONF_PATH`). This prevents config drift between Kconfig and the
  simulator. Put device-only switches in `#ifdef ESP_PLATFORM`.
- For deterministic screenshots, drive time manually (`lv_tick_set_cb` returning a fake clock), advance it in
  fixed steps, call `lv_timer_handler()` and capture at the given `t_ms`. Use fixed fonts, no randomness, and
  the same LVGL tag. Pixel compare with a small tolerance, because float trig in arcs can differ between
  compilers.
- Mask the round display in the simulator: draw outside the 466 circle as dark grey so designers can see the
  clipping.
- Agent loop: `cmake --build sim/build && ctest` (model plus screenshots) takes seconds and needs no hardware.
  Flash only for integration.

---

## 5. OTA, partitions, security, logs

### Partition table (32 MB)

ESP32-S3 with **quad** flash above 16 MB: data access through `esp_flash` works (the GD chip driver supports
4-byte addressing). Cache-mapping (XIP or mmap) above 16 MB needs the **experimental**
`CONFIG_BOOTLOADER_CACHE_32BIT_ADDR_QUAD_FLASH` (needs `IDF_EXPERIMENTAL_FEATURES`). Therefore put **all app
slots and any mmap'd asset partitions below 16 MB** and put LittleFS, which is read through `esp_partition_read`,
above it. Verify that LittleFS works across the 16 MB boundary on this chip early.

```csv
# Name,    Type, SubType,  Offset,    Size,      Flags
nvs,       data, nvs,      0x9000,    0x6000,
otadata,   data, ota,      0xF000,    0x2000,
phy_init,  data, phy,      0x11000,   0x1000,
factory,   app,  factory,  0x20000,   0x300000,    # 3 MB recovery app (Wi-Fi + OTA + minimal UI)
ota_0,     app,  ota_0,    0x320000,  0x600000,    # 6 MB
ota_1,     app,  ota_1,    0x920000,  0x600000,    # 6 MB
coredump,  data, coredump, 0xF20000,  0x40000,     # 256 KB
assets,    data, littlefs, 0xF60000,  0x10A0000,   # about 16.6 MB, crosses 16 MB (esp_flash only)
```

- Littlefs component: `joltwallet/littlefs` (registry). Put fonts, images and sounds in `assets`, which can be
  updated separately from the app (versioned manifest).
- Recovery: the bootloader's `CONFIG_BOOTLOADER_FACTORY_RESET` (hold a GPIO at boot, erase otadata and optionally
  `nvs`) boots `factory`. GPIO0 is a strapping pin, and holding it at reset enters ROM download mode, so it is
  not usable for this. Candidate: GPIO3 (PWR key mirror, `FACTORY_RESET_PIN_HIGH`) (verify that the AXP's
  long-press power-off does not interfere). Also provide a software path:
  `esp_ota_set_boot_partition(factory)` from a menu or a bridge command.
- **Flashing the first time erases the factory firmware.** The full flash backup made with esptool lets you
  restore it (`esptool write-flash 0 backup.bin`).

### Update transport

- **Development (fastest loop): local HTTP push.** The device runs `esp_http_server` with `POST /ota` that streams
  the body into `esp_ota_begin/write/end` and then reboots. The bridge or CLI runs
  `idf.py build && curl --data-binary @build/agentpebble.bin -H "Authorization: Bearer $TOKEN" http://agentpebble-xxxx.local/ota`.
  A 2 to 3 MB image at about 1 MB/s over Wi-Fi, plus about 5 to 8 s for flash erase and write, plus a few seconds
  for an incremental build, comes to **15 to 25 s** total. Erase progressively with
  `esp_ota_begin(..., OTA_WITH_SEQUENTIAL_WRITES)` instead of erasing the whole slot up front. Add compression
  or delta updates (`espressif/esp_delta_ota`) only if needed.
- **Release: pull with `esp_https_ota`** from GitHub Releases (TLS with the cert bundle) or from the bridge
  (HTTP on the LAN plus signature verification). The bridge tells the device "version X available, sha256,
  URL". Do not use ArduinoOTA: it is Arduino-only and offers nothing over the HTTP push.
- **Rollback:** `CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`. A new image boots as `PENDING_VERIFY`. Call
  `esp_ota_mark_app_valid_cancel_rollback()` only after Wi-Fi is up and the bridge WebSocket has handshaken
  (or after 60 s of healthy UI). Otherwise reboot and fall back. Leave
  `CONFIG_BOOTLOADER_APP_ANTI_ROLLBACK` **off**, because it burns eFuses.

### Signing, secure boot and flash encryption

- **Do not burn eFuses on prototypes.** Secure Boot v2, flash encryption (release mode) and anti-rollback write
  one-time eFuses. Mistakes brick the board or lock it to one key forever, and they also block reflashing by
  contributors. `espefuse` operations are irreversible.
- For an open-source device, recommend **`CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT` +
  `CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT`** (RSA-3072 or ECDSA). The running app verifies OTA images
  before switching, and no eFuses are touched. Note: this protects only the OTA path, not USB flashing (which is a
  feature for hackers). Official release builds are signed with a CI-held key, and self-builders generate
  their own key (`espsecure generate-signing-key`). Make the requirement a Kconfig option that is off for
  local dev builds.
- Authenticate the dev OTA endpoint (per-device token stored in NVS during provisioning, LAN only) and
  disable it in release builds or put it behind a "developer mode" switch.
- Leave the USB-Serial/JTAG enabled. NVS encryption is optional, and without flash encryption the Wi-Fi credentials
  are readable by anyone with physical access. Document this.

### Logs over Wi-Fi

- `esp_log_set_vprintf()` hook: tee into a PSRAM ring buffer (about 64 KB) and keep UART/USB output.
- Expose the logs on the **same WebSocket to the bridge** (a `log` message type) or on a `GET /logs` WebSocket
  on the device. The bridge shows them (`agentpebble logs -f`) and saves them to a file for agents.
- Core dumps go to the `coredump` partition (`CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH`, ELF format) and are fetched
  over HTTP (`GET /coredump`) and decoded on the Mac with `idf.py coredump-info`.
- Add `GET /status` (version, partition, heap, PSRAM, FPS, RSSI, uptime, reset reason) for scripted
  health checks.

---

## 6. Multi-board portability (without overengineering)

Facts about the later boards:

- **M5Stack CoreS3 SE**: ESP32-S3, 16 MB flash, **8 MB quad PSRAM (it does have PSRAM)**, 2.0" ILI9342C 320x240
  SPI, FT6336U touch, AXP2101 + AW9523B IO expander, ES7210 mics, AW88298 amp. No IMU and no camera (both
  removed versus the CoreS3). https://docs.m5stack.com/en/core/M5CoreS3%20SE . BSP: `espressif/m5stack_core_s3`
  (4.0.0, `esp_lvgl_port ^2`, IDF >=5.4). Verify that it works on the SE, which lacks the camera and IMU.
- **M5Stack Core2**: ESP32-D0WDQ6-V3 (classic ESP32, LX6, no USB-OTG), 16 MB flash, 8 MB quad PSRAM, 2.0"
  ILI9342C 320x240 (LCD changed to ILI9342E in 2026 batches), FT6336U, **AXP192** (Core2 **v1.1** uses AXP2101),
  vibration motor, MPU6886, BM8563 RTC, NS4168 amp, SPM1423 PDM mic. https://docs.m5stack.com/en/core/core2 .
  BSP `espressif/m5stack_core_2`. The classic ESP32 has slower PSRAM (SPI, 40/80 MHz), so expect lower FPS.
  320x240 is still fine.
- `espressif/esp-bsp` also has `m5dial` (a round 240x240 display), a cheap second round test target.

Strategy:

1. **One IDF project, one board component per board**, selected by a Kconfig choice in `pebble_hal`
   (`CONFIG_PEBBLE_BOARD_WS_AMOLED175C`, ...). CMake adds only the selected board component (`REQUIRES` via
   `idf_build_get_property` / `if(CONFIG_...)`) so the other BSPs are not downloaded. Use idf_component.yml
   `rules: - if: "$CONFIG{PEBBLE_BOARD_...} == True"` (component manager conditional deps, verify syntax).
2. **Per-board sdkconfig**: `sdkconfig.defaults` (common) plus `sdkconfig.defaults.<board>` and
   `SDKCONFIG=build-<board>/sdkconfig`. Build with
   `idf.py -B build-ws -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.ws_amoled175c" build`.
   Also set per-board partition CSVs, since flash sizes are 32 vs 16 MB.
3. **Narrow HAL** (`pebble_hal/hal.h`), about 10 functions: `hal_display_info()` (w, h, shape
   ROUND/RECT, dpi class, safe inset), `hal_brightness_set()`, `hal_display_power()`, `hal_battery()`,
   `hal_haptic(pattern)` (no-op unless Core2), `hal_buttons_poll()`, `hal_imu_event()` (optional),
   `hal_beep()`. LVGL display and input registration stays in the board component. The UI only gets
   `lv_display_t*` plus `hal_display_info`.
4. **Resolution-independent UI**: one layout module with two profiles, **round** (radial: a central status,
   agents as arc segments or orbiting dots, safe area = the inscribed square of about 330 px plus ring zones) and
   **rect** (header + list/cards). Write sizes as percentages and use LVGL flex/grid. Choose fonts per size class
   (`small/medium/large`) from the profile. Do not try to scale one design. Both profiles share the model,
   animations and components (agent badge, quota ring, toast).
5. v1 implements only `board_ws_amoled175c` and `hal_sim`. Keep the HAL header and the profile switch from day
   one, and leave everything else until the M5 boards arrive.

---

## 7. Wi-Fi provisioning and bridge discovery

Options:

- **Serial provisioning over USB from the bridge (recommended for v1 and dev).** The device listens on the
  USB-Serial/JTAG console for a line protocol (e.g. `{"cmd":"provision","ssid":..,"psk":..,"bridge":"host:port","token":..}`)
  and stores it in NVS. The bridge runs `agentpebble provision --port /dev/cu.usbmodem*` and can read the SSID
  from macOS and ask for the password. This needs no phone, is scriptable by agents, and also sets the shared
  auth token. Implement it on the existing `esp_console`/stdin. Note: only one process may hold the port, so it
  conflicts with `idf.py monitor`.
- **BLE provisioning** for non-developer users: `espressif/network_provisioning` (registry, about 1.2.x; this
  replaces in-tree `wifi_provisioning`, which is removed in IDF 6.0, so use the component now, see
  https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/migration-guides/release-6.x/6.0/provisioning.html).
  It works with the "ESP BLE Provisioning" iOS/Android apps and `esp_prov.py`, and supports a custom endpoint to
  pass the bridge address and token. Use NimBLE, security 1 or 2 with a PoP shown **on the display** (we have a
  screen), and release BT memory afterwards (`esp_bt_mem_release`).
- **SoftAP captive portal** as a fallback (no app needed, but it needs a DNS hijack, an HTML page and a web
  server, and iOS captive-portal quirks make it clunky). Low priority.
- Show a QR code on the display (`lv_qrcode`) for the BLE app payload or SoftAP credentials.

**Discovery:** `espressif/mdns` (1.15.x).

- The bridge advertises `_agentpebble._tcp` (TXT: `v=1`, `path=/ws`, `id=<bridge id>`). The device queries it
  (`mdns_query_ptr`), prefers the bridge ID it was paired with, and falls back to the host:port stored at
  provisioning.
- The device advertises `agentpebble-<last 2 bytes of the MAC as hex>.local` and `_agentpebble-dev._tcp` for OTA
  and logs. Do not publish the full MAC in docs or logs.
- macOS: Bonjour works natively (`dns-sd -B _agentpebble._tcp`). Node has `bonjour-service` or
  `@homebridge/ciao`. macOS 15+ requires the **Local Network** privacy permission for the app that opens
  LAN connections. A terminal-launched Node bridge inherits the terminal's permission, but a packaged app must
  declare `NSLocalNetworkUsageDescription` and `NSBonjourServices`.
- Use a WebSocket with app-level pings, reconnect with backoff and a pairing token in the first message.
  Encrypt (wss) only if needed. On the LAN, a token plus HMAC on messages is a reasonable v1.

---

## Appendix: local environment check

- ESP-IDF v5.5.2 is installed. The component manager cache already contains (versions):
  `waveshare/esp32_s3_touch_amoled_1_75c` 3.0.0, `waveshare/esp_lcd_touch_cst9217` 2.0.0,
  `espressif/esp_lcd_co5300` 2.2.0, `espressif/esp_lvgl_adapter` 0.6.4, `espressif/esp_lvgl_port` 2.9.0,
  `lvgl/lvgl` 9.2.2 and 9.5.0, `espressif/esp_codec_dev` 1.5.11 and 1.6.2, `espressif/mdns` 1.15.1,
  `espressif/esp_lcd_touch` 1.2.1, `espressif/esp_lcd_touch_ft5x06` 1.1.1 (FT6336-compatible),
  `espressif/esp_lcd_ili9341` 2.1.0 (ILI9342C-compatible), `espressif/esp_io_expander` 1.2.1,
  `espressif/esp_lv_decoder`, `esp_lv_fs`, `esp_mmap_assets`, `freetype`, `libpng`, `zlib`, `button`, `knob`,
  `kevincoooool/pmic_axp2101` 1.1.2. A first build should therefore resolve mostly offline.
- The Waveshare LVGL 9 demo (`examples/esp-idf/02_lvgl_demo_v9`) is the quickest bring-up reference:
  `sdkconfig.defaults` with QIO, 32 MB, octal PSRAM 80 MHz, LVGL perf options, and a 4 MB factory partition.
