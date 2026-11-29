# Protocol fixtures

Scenario streams for the simulator, the bridge mock mode and tests. All data is invented.
Each line is one JSON object:

| Line | Meaning | Who reads it |
|---|---|---|
| `{"after_ms":N,"frame":{…}}` | A bridge → device frame (`docs/protocol.md`), sent N ms after the previous line | everyone |
| `{"after_ms":N,"sim":{"conn":"searching","detail":"…"}}` | Device-side connection change: `no_wifi`, `searching`, `connecting`, `connected`, `auth_failed`, `updating` | simulator only |
| `{"after_ms":N,"sim":{"ota":42}}` / `{"sim":{"button":true}}` | OTA progress / hardware button | simulator only |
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
| `edge_cases` | 26 tasks (24 kept), long titles, Unicode and emoji, unknown fields, frames and enums, out-of-range numbers, malformed raw frames |
