# Protocol fixtures

Scenario streams for the simulator, the bridge mock mode and tests. All data is invented.
Each line is one JSON object:

| Line | Meaning | Who reads it |
|---|---|---|
| `{"after_ms":N,"frame":{…}}` | A bridge → device frame (`docs/protocol.md`), sent N ms after the previous line | everyone |
| `{"after_ms":N,"sim":{"conn":"searching","detail":"…"}}` | Device-side connection change: `no_wifi`, `searching`, `connecting`, `connected`, `auth_failed`, `updating`, `provisioning` | simulator only |
| `{"after_ms":N,"sim":{"ota":42}}` / `{"sim":{"button":true}}` | OTA progress / hardware button | simulator only |
| `{"after_ms":N,"sim":{"wake":"pickup"}}` | IMU pick-up (`pebble_app_on_wake`) | simulator only |
| `{"after_ms":N,"sim":{"crash":{…crash frame…}}}` | The HAL reports this crash at the next connect | simulator only |
| `{"after_ms":N,"sim":{"power":{"percent":15,"charging":false,"usb":false}}}` | Battery reading (`percent` -1 = unknown; `{"battery":false}` = no battery); the app re-reads it at once | simulator only |
| `{"after_ms":N,"raw":"{not json"}` | Verbatim (possibly malformed) bytes, for robustness tests | simulator only |

Bridges should replay `frame` lines and skip the others. If a scenario sets no `sim.conn` at time 0,
the simulator starts it as connected.

| Fixture | Shows |
|---|---|
| `idle` | Nothing running and a few settled tasks |
| `busy` | Four agents running, one with two subagents, plus queued and completed tasks |
| `attention` | An approval and a question arrive, with notifications |
| `completed_burst` | Three completions in quick succession |
| `failure` | A test run fails, with an error notification |
| `quota_low` | Sessions 85–98 % used, a `limited` task, and a stale provider |
| `disconnected` | No Wi-Fi → searching → connecting → auth failed → connected → OTA |
| `edge_cases` | 26 tasks (24 kept), long titles, Unicode and emoji, unknown fields, frames and enums, out-of-range numbers, malformed raw frames. Deliberately v1: no `utc_offset` (no clock shown) |
| `settings` | v1.1 `settings` (full, then a partial update with an unknown key) |
| `quiet_hours` | Host at UTC-8 (23:06 local) inside a 22:00–07:00 window: a completion toast is dropped, an approval shows silently |
| `ambient` | Ambient on, dim after 5 s, a question pending (never turns off), IMU pick-up at 9 s |
| `subagents` | A parent with 5 listed children (done, running with progress, running, approval, queued) of 6 reported |
| `respond_ok` | Approval with 3 `options` + card, `respond.result` ok at ~4 s, then the request clears |
| `respond_error` | Approval with 2 `options`, `respond.result` error "Request expired" |
| `respond_question` | A question with 4 `options` |
| `crash` | Previous boot panicked: the device sends `crash` right after `hello` |
| `no_wifi` | Just "No Wi-Fi" (the long-press to start Bluetooth setup is driven from `sim/shots.txt`) |
| `battery` | Idle, then the battery goes 15 % → 7 % → charging → full on USB → unknown → no battery, one step a second |
| `provisioning` | No Wi-Fi, then BLE provisioning with `PROV_pebble-a1b2 123456` (`sim.conn` `provisioning`) |
| `voice_reply` | v1.2 `hello.voice`; a reply transcript for session `v_1` at ~3 s, `voice.result` ok at ~5.6 s |
| `voice_status` | A status question: transcript (no actions), `voice.reply`, then `audio.start`/`audio.end` (no PCM: fixtures are text) |
| `voice_new` | A new-task transcript with three projects, then `voice.result` error "No operate credential" |

All `hello`/`ping` frames except in `edge_cases` carry `utc_offset` (v1.1). Fixtures that answer a
`respond` replay their `respond.result` on a fixed timeline; a device that did not respond ignores it. The voice
fixtures answer session id `v_1` (the first session after boot); `sim/shots.txt` presses the mic with `mic=0|1:MS`.
