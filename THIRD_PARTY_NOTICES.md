# Third-party notices

AgentPebble's original code is MIT licensed. The project uses or adapts the following:

| Component | License | Use |
|---|---|---|
| [LVGL](https://github.com/lvgl/lvgl) | MIT | UI library (dependency); `firmware/config/lv_conf.h` is derived from its template |
| [ESP-IDF](https://github.com/espressif/esp-idf) | Apache-2.0 | Firmware framework (dependency) |
| Waveshare ESP32-S3-Touch-AMOLED-1.75C BSP | see component | Board bring-up (dependency) |
| [T3 Code](https://github.com/pingdotgg/t3code) | MIT | `bridge/src/adapters/t3/` ports thread-phase logic (`agentAwareness.ts`, `Sidebar.logic.ts`); see `bridge/LICENSE.t3code` |

Files adapted from Apache-2.0 projects (e.g. Meta's Muse Gadget SDK) keep their original copyright header
and a "Modified by AgentPebble contributors" note. Each must be listed here.
