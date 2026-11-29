# Third-party notices

AgentPebble's original code is MIT licensed. The project uses or adapts the following:

| Component | License | Use |
|---|---|---|
| [LVGL](https://github.com/lvgl/lvgl) | MIT | UI library (dependency); `firmware/config/lv_conf.h` is derived from its template |
| [ESP-IDF](https://github.com/espressif/esp-idf) | Apache-2.0 | Firmware framework (dependency) |
| Waveshare ESP32-S3-Touch-AMOLED-1.75C BSP (`waveshare/esp32_s3_touch_amoled_1_75c`) | Apache-2.0 | Board bring-up: I2C, CO5300 panel, CST9217 touch (dependency, not modified) |
| `espressif/mdns`, `espressif/esp_websocket_client` | Apache-2.0 | mDNS and the bridge WebSocket client (dependencies) |
| [T3 Code](https://github.com/pingdotgg/t3code) | MIT | `bridge/src/adapters/t3/` ports thread-phase logic (`agentAwareness.ts`, `Sidebar.logic.ts`); see `bridge/LICENSE.t3code` |
| [ESP Web Tools 10.1.1](https://github.com/esphome/esp-web-tools/tree/10.1.1) | Apache-2.0 | Bundled in `web/vendor/install-button.js` for the Pages flasher |
| Material Web, esptool-js, Improv Wi-Fi Serial SDK | Apache-2.0 | Bundled ESP Web Tools dependencies |
| Lit, LitElement, lit-html, @lit/reactive-element | BSD-3-Clause | Bundled ESP Web Tools dependencies |
| atob-lite | MIT | Bundled ESP Web Tools dependency |
| pako | MIT and Zlib | Bundled ESP Web Tools dependency |
| tslib | 0BSD | Bundled ESP Web Tools dependency |

The [web bundle license notices](web/vendor/LICENSES.txt) record the exact versions and
include the upstream license texts. The bundle also retains license comments from its sources.

Files adapted from Apache-2.0 projects (e.g. Meta's Muse Gadget SDK) keep their original copyright header
and a "Modified by AgentPebble contributors" note. Each must be listed here.
