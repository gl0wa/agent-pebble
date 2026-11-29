# AgentPebble bridge

The bridge reads T3 Code activity and provider quotas and can also observe standalone Claude Code and Codex CLI sessions. It serves the AgentPebble device protocol, including opt-in v1.2 voice, on `/device` and runs on macOS or Linux with Node.js 22 or newer.

## Setup

From the repository root, install the dependencies, issue a token and start the bridge.

```sh
cd bridge
npm ci
bin/pebble t3-login
bin/pebble run
```

`t3-login` uses the desktop shim at `~/.t3/bin/t3`, a `t3` on PATH, or the bundled T3 Code (Beta) CLI on macOS. It captures a 30-day `orchestration:read` credential in a private file.

```sh
t3 auth session issue --scope orchestration:read --label agent-pebble-bridge --ttl 30d --token-only
```

The default environment discovers the local host and port from `~/.t3/userdata/server-runtime.json`.
The bridge checks for orchestration protocol 2 and reconnects with exponential backoff. It ignores
unknown fields and warns without logging server content if the advertised protocol differs. Bridge files live
under `~/.config/agentpebble`, or `$XDG_CONFIG_HOME/agentpebble`. The default read credential is
`t3-token` there. `PEBBLE_T3_TOKEN_FILE` can override it for local subscriptions and regular
`t3-login`. Credential files must be owned by the current user and have mode `0600`.

## Configuration

`bin/pebble config path` prints the config location, `bin/pebble config get [key]` shows the effective
configuration, and `bin/pebble config set <key> <value>` writes a change to `config.json`. Keys can be
nested, as in `device.volume`. Pass booleans, numbers, arrays, and objects as JSON. Enter times as
`HH:MM`, for example `bin/pebble config set device.quiet_start 22:00`. The file is optional and
omitted settings use these defaults.

```json
{
  "environments": [{ "id": "t3", "name": "T3 Code", "kind": "t3" }],
  "adapters": { "claude": false, "codex": false, "t3Linked": false, "port": 8789, "idleSeconds": 120, "expireSeconds": 3600, "dedupT3": true },
  "device": {
    "sound": true, "volume": 60, "quiet_start": "00:00", "quiet_end": "00:00",
    "brightness": 80, "dim_s": 300, "off_s": 1800, "ambient": false, "pickup_wake": true
  },
  "notifications": ["completed", "failed", "needs_approval", "needs_input", "limited", "info"],
  "respond": { "enabled": false },
  "voice": { "enabled": false, "model": "base.en", "language": "en" }
}
```

Volume is 0–100 and brightness is 1–100. The dim and off delays are seconds (0–65535), with 0 disabling
the respective timer. Quiet hours follow the bridge's time zone, including DST. They can cross midnight.
Equal start and end times disable quiet hours. An empty notification list disables all forwarding.
The daemon applies valid edits live and sends device settings after the initial state and on edits.
If a running daemon encounters invalid config, it retains the last valid display and environment
settings and disables responding and voice until the file is valid again.

### Codex plan quotas

The bridge starts a local `codex app-server` when it finds Codex on its `PATH`. On macOS it also checks
standard Homebrew locations and the CLI bundled with ChatGPT. The App Server uses the existing **Codex
CLI** login on the bridge host. Run `codex login` if that CLI needs a ChatGPT sign-in. This works independently
of the standalone Codex activity adapter and uses the local CLI account even when T3 uses a separate login.

The bridge reads the main Codex plan bucket at startup, listens for updates, and polls every five minutes.
When T3 also supplies Codex quota windows, the bridge uses the source with the newer sample. An older
sample stays visible as stale if its source temporarily fails and no newer windows are available. Available
windows depend on the plan and what Codex reports. [Codex App Server documentation](https://learn.chatgpt.com/docs/app-server#6-rate-limits-chatgpt)

Set `bin/pebble config set quotas.codexAppServer false` to disable this source. The daemon applies the
setting live. Omit the key to enable discovery automatically. Mock replay uses its fixture quotas.

## Multiple T3 environments

Configure up to eight environments across T3 and standalone sources. IDs must be unique, use 1–16 ASCII letters, digits, underscores
or hyphens, and start with a letter or digit. Names use up to 32 UTF-8 bytes. At most one environment
can omit `url` to use local runtime discovery. For an explicit URL, the credential defaults to
`<configDir>/<id>-token`. An optional `tokenFile` in JSON must be an absolute path. Each environment
connects independently and is marked offline on the device when it disconnects. `env list` reports
the same status. HTTP requests and WebSocket handshakes have a five-second timeout. `env remove` takes an environment
out of the running bridge while leaving its credential file available for separate revocation.

```sh
bin/pebble env add devbox --url https://devbox.example.test --token-file /path/to/devbox-token
bin/pebble env list
bin/pebble env remove devbox
```

### Pair a devbox over HTTPS

Open **Settings → Sharing & access** on the devbox's T3 environment. Create a single-use pairing
code with `orchestration:read` and choose **Copy code only**. On the bridge host, run the following
from `bridge/`, substituting your devbox's tailnet URL. Paste the code at the hidden prompt.

```sh
bin/pebble env pair devbox --url 'https://devbox.<tailnet>.ts.net'
bin/pebble env list
```

To approve or answer from the Pebble, create a fresh code with `orchestration:operate` in the same
T3 settings and run the following. Keep both credentials so the bridge can subscribe and respond
separately.

```sh
bin/pebble env pair devbox --url 'https://devbox.<tailnet>.ts.net' --scope operate
bin/pebble config set respond.enabled true
```

Pairing requires HTTPS, with HTTP permitted for loopback development. Use `--name 'Devbox'` to set
the display name and `--code-file <path>` to read one code from a private file in noninteractive use.
The bridge exchanges the code at `/oauth/token` and writes the credential to `devbox-token` or
`devbox-operate-token` in the config directory with mode `0600`. Pair again with the same ID and URL
to rotate either scope. Use a different ID when moving to a different origin.

T3 v0.1.11 and v0.1.12 issue one-hour DPoP access tokens for direct pairing when the exchange
includes a proof. Each credential file contains its private key and recorded expiration. The bridge
renews against the same origin and with the same key when the access token has five minutes or
less left. Successful renewal extends T3's 30-day renewal window. If the window closes, or the
server revokes the session, use a fresh code and pair again. If a server returns a bearer token,
the bridge uses the reported expiration and requires a fresh code after it expires.
[T3 v0.1.11 token exchange](https://github.com/pingdotgg/t3code/blob/v0.1.11/apps/server/src/auth/http.ts)

`run --t3-url <url>` remains a one-environment override and uses the default read token path unless
`PEBBLE_T3_TOKEN_FILE` is set.

### Import linked T3 environments (experimental)

On T3 Code v0.1.12, the bridge can reuse **existing full-access links** from its local T3 server
to pair remote servers in one command. Both ends need **Settings → Labs → Linked environments**
enabled. Create outgoing links from the bridge host in **Settings → Environments → Linked environments**.
Each target needs an HTTPS address the bridge host can reach, such as Tailscale HTTPS.

```sh
bin/pebble config set adapters.t3Linked true
bin/pebble env import-linked
bin/pebble env list
```

The import uses a five-minute local T3 session with access-management permission. The daemon
uses the resulting per-host read-only sessions through its regular WebSocket adapter. If you
also want remote device responses, run `env import-linked --operate` and enable `respond.enabled`.
The operate sessions have their own credentials. Use the usual `t3-login` for the local adapter.

The command reports imported, skipped and failed counts. It skips lower-access or currently
unreachable links and preserves manually configured entries for the same origin. It re-pairs
previously imported entries when run again. Disabling the flag stops future imports. To remove an
imported environment from the device, use `env remove` and revoke its AgentPebble sessions on the
remote T3 server in **Sharing & access**. The client sessions have their own revocation lifecycle.
See the [source review](../docs/research/t3-linked-environments.md).

## Standalone Claude Code and Codex CLI

Enable either source with `bin/pebble adapters install claude|codex` and
`bin/pebble config set adapters.claude|adapters.codex true`, choosing the corresponding provider in
each command. Use `--dry-run` to preview provider settings edits and `adapters uninstall` to remove
AgentPebble's hooks. In Codex, approve the new user hooks in `/hooks`. See the adapter guide for the
full install sequence, T3 deduplication, and the loopback hook receiver. [Adapter guide](../docs/adapters.md)

## Commands

Run these commands from `bridge/`.

| Command | Result |
| --- | --- |
| `bin/pebble run` | Start the daemon on port 8787 and advertise `_agentpebble._tcp` over mDNS. |
| `bin/pebble run --listen 127.0.0.1 --port 8787 --no-mdns` | Bind the device interface to loopback for local testing. |
| `bin/pebble run --mock test/fixtures/demo.jsonl --loop` | Replay a JSONL scenario and restart it when it ends. Without `--loop`, the daemon serves the last state after playback. |
| `bin/pebble env pair <id> --url <url> [--scope read\|operate] [--name <name>] [--code-file <path>]` | Pair or renew the setup for one T3 environment and one scope. |
| `bin/pebble adapters install\|uninstall claude\|codex [--dry-run]` | Add or remove AgentPebble's standalone CLI hooks. |
| `bin/pebble voice setup` | Download and verify the configured Whisper model. |
| `bin/pebble voice test <wav>` | Transcribe a WAV locally and print the detected intent. |
| `bin/pebble devices` | List paired devices and their grants, plus connection, focus and telemetry when available. |
| `bin/pebble devices grant\|revoke <id> voice\|respond` | Manage a paired device's action grants. |
| `bin/pebble provision --port <tty> --ssid <ssid> --wifi-pass-file <path> --bridge auto` | Provision over USB and save the random per-device token in `devices.json`. |
| `bin/pebble provision --ble --ssid <ssid> --wifi-pass-file <path> --bridge auto` | Provision over Bluetooth LE with the PIN shown on the device. |
| `bin/pebble ota <device-or-host>` | Stream the ESP-IDF app image and report upload progress. The default image is `firmware/build/agentpebble.bin` in the repository. |
| `bin/pebble ota <device-or-host> --bin <path>` | Upload an app image from another build directory. |
| `bin/pebble logs <device> [--level W] [--tag wifi] [--since 5m]` | Follow device logs with optional minimum level, exact tag, and replay. |
| `bin/pebble crashes [--decode --elf <path>]` | List stored crash reports, with optional address decoding. |
| `bin/pebble state` | Print the current device state for debugging. |

Provisioning accepts a Wi-Fi password from `PEBBLE_WIFI_PASS` or `--wifi-pass-file`. The file takes precedence. Use `--bridge <host>:8787` if the device cannot discover the daemon. For USB, close other serial monitors before provisioning. You can omit Wi-Fi or bridge settings to keep the device's current values.

For BLE, put the device in provisioning mode and wait for `PROV_pebble-xxxx` and a six-digit PIN on its screen. The CLI prompts for the PIN without echoing it. For noninteractive use, pass `--pin-file <path>` with those six digits on one line, including any leading zeros. If multiple devices are nearby, select the displayed ID with `--device pebble-xxxx`. BLE requires `--ssid` and defaults to `--bridge auto`. For an open Wi-Fi network, leave `PEBBLE_WIFI_PASS` unset and omit `--wifi-pass-file`.

BLE uses the optional native dependency `@stoprocent/noble` on Node.js 22 or newer. On macOS, turn on Bluetooth and grant access to the terminal app running the CLI under **System Settings → Privacy & Security → Bluetooth**. The command reports success after the device confirms Wi-Fi connectivity and stores the device token in `devices.json`.

OTA accepts the registered `pebble-xxxx` ID, its `.local` hostname, or a known IP address. If only one device is registered you can supply its address directly. The bridge checks the device ID at `GET /info` before streaming the binary to `POST /ota`.

Run the development server and checks from the same directory.

```sh
npm run dev -- --mock test/fixtures/demo.jsonl
npm run typecheck
npm test
node test/smoke.mjs
node test/standalone-smoke.mjs
npm run build
```

`npm run dev` runs the TypeScript source with tsx. `bin/pebble` uses the compiled CLI when `dist/` exists and tsx otherwise.

## Service

Build the bridge before installing or updating its service.

```sh
npm run build
bin/pebble service install --dry-run
bin/pebble service install
bin/pebble service status
bin/pebble service logs
bin/pebble service uninstall
```

The service runs the compiled CLI using absolute Node and checkout paths captured at install time.
On macOS it uses a KeepAlive LaunchAgent at `~/Library/LaunchAgents/dev.agentpebble.bridge.plist`
and writes stdout and stderr to `~/Library/Logs/AgentPebble/`. On Linux it uses a systemd user unit
at `$XDG_CONFIG_HOME/systemd/user/dev.agentpebble.bridge.service` (default `~/.config/systemd/user/`)
and logs to the user journal. `--dry-run` prints the unit without writing it or contacting the service manager.
The service listens on the standard device port and needs exclusive use of that port and the
config directory's control socket.

## Device logs and crash reports

`logs` follows live lines. Add `--since` to replay available entries first, using a duration such as
`5m`, Unix seconds, or an ISO timestamp. The daemon retains the latest 512 lines across devices
in memory. Level filtering is a minimum severity in `V, D, I, W, E` order, and `--tag` matches exactly.
Terminals display coloured lines, with `NO_COLOR` supported. Pipes receive JSON lines unless
`--color` is set.

Authenticated devices can upload a crash report after their hello. Reports are stored as private
JSON files under `<configDir>/crashes/<device>-<ts>.json`. To decode addresses, supply the ELF
from exactly the crashing firmware build.

```sh
bin/pebble crashes --decode --elf ../firmware/build/agentpebble.elf
```

The bridge searches `PATH` and the ESP-IDF downloads for `xtensa-esp32s3-elf-addr2line`. Run
`crashes` by itself to read the reports without the toolchain.

## Subagent activity

The shell stream supplies thread phases and lineage. At T3 Code v0.1.12, `getThreadFamily` returns the same shell rows for a family. `omitIdleSubagents` preserves live child shells, and `omitOlderSettled` trims older settled top-level threads. Native subagent activity can still be missing from the shell because its status and progress live in subagent records. The `getNativeChildWork` RPC reads Antigravity transcripts for a known child. See [the orchestration contract](https://github.com/pingdotgg/t3code/blob/v0.1.12/packages/contracts/src/orchestrationV2.ts), [the shell filters](https://github.com/pingdotgg/t3code/blob/v0.1.12/apps/server/src/orchestration-v2/ShellStream.ts), and [the native-child query](https://github.com/pingdotgg/t3code/blob/v0.1.12/apps/server/src/orchestration-v2/NativeChildWorkQuery.ts).

The bridge uses bounded `orchestration.subscribeThread` snapshots and `subagent.updated` events on the existing read-only connection. This supplies changes as they happen from the same records T3 uses for Claude-native and app-owned work, without polling snapshots. T3 registers each subscription as a viewer, which raises commit priority. The bridge keeps at most six detail subscriptions for starting, running, or waiting threads and interrupts them when those threads leave the selection. See [the WebSocket handlers](https://github.com/pingdotgg/t3code/blob/v0.1.12/apps/server/src/ws.ts), [Claude's subagent projection](https://github.com/pingdotgg/t3code/blob/v0.1.12/apps/server/src/orchestration-v2/Adapters/ClaudeAdapterV2.ts), and [the delegated-task projection](https://github.com/pingdotgg/t3code/blob/v0.1.12/apps/server/src/orchestration-v2/Orchestrator.ts).

The bridge merges detail records with any matching child shells, counts active children before applying the 24-task display cap, and gives attention and running parents priority. Observed settled subagents remain eligible for display for 60 seconds.

## Security model

T3 credentials stay on the host. The bridge keeps display fields and usage-limit windows from the shell, server-config and selected thread streams. It processes thread snapshots and events in memory and discards transcript content, subagent prompts and results, paths, provider account fields, and server settings. Request summaries and notices use generic text. Device focus is tracked per connection.

Devices authenticate by bearer token. The bridge stores their credentials in `devices.json` with mode `0600` and reloads the file for new connections and keepalive checks. Deleting a device entry revokes it. The device WebSocket and OTA HTTP traffic are plaintext on the LAN, so pair and operate on a trusted network. Use an HTTPS T3 URL when connecting across a network. The debug and log commands use a Unix socket inside the private config directory.

### Respond from the device

Responding is off by default. To opt in for the locally discovered T3 environment, issue a separate
30-day credential and enable the setting.

```sh
bin/pebble t3-login --operate
bin/pebble config set respond.enabled true
bin/pebble devices grant <id> respond
```

The local operate token lives in `t3-operate-token`. Explicit-URL environments use their own
credential from `env pair --scope operate`. The bridge verifies the operate scope against each
environment and uses a fresh ticket and dedicated socket for every `orchestration.dispatchCommand`.
The task ID selects the environment. The shell, config, and thread-detail subscriptions use the
separate read credential. T3's operate scope also permits starting and stopping threads and
sending messages. Protect and revoke the credential as you would a T3 login.

The device requires a hold to confirm. The bridge re-authenticates the device against the registry
and verifies the current pending request and option it sent to that connection before dispatching.
Approvals can offer Approve once and Deny. Session-wide approvals stay in T3.
Questions can offer up to four choices from one single-select prompt. Voice can answer a single
free-text question. Multi-select, multi-question and user-only requests remain in T3. A parent that displays a child's pending
request exposes it as a status indicator, while answering uses the child task's card. Options depend
on the bounded thread-detail subscriptions described above. The bridge rate-limits requests and
writes a content-free audit line with opaque task and option IDs to stderr.

To disable responding, set `respond.enabled` to `false`. Removing the operate token file also removes
the bridge's ability to dispatch. Use `t3 auth session list` and `t3 auth session revoke` to revoke
the server credential.

## Voice

Install whisper.cpp and run the setup command from `bridge/`. On macOS the Homebrew package
installs `whisper-cli`. On Linux, put the upstream `whisper-cli` executable on the bridge's
`PATH`. Install `espeak-ng` on Linux for spoken status replies. macOS uses `say` and `afconvert`.

```sh
brew install whisper-cpp
bin/pebble voice setup
bin/pebble devices grant <id> voice
bin/pebble config set voice.enabled true
```

Setup downloads the configured model to `<configDir>/models/` and checks its SHA-256 against the
[official whisper.cpp model repository](https://huggingface.co/ggerganov/whisper.cpp/tree/5359861c739e955e79d9a303bcbc70fb988958b1).
The default is `base.en`. To use `small.en`, set `voice.model` and rerun setup. For other languages,
use `base` and set `voice.language` to a Whisper language code or `auto`. Reconnect the device to
receive the voice capability in its next handshake. A device needs v1.2 voice support and a microphone.

Status queries, such as “what needs me?” or “how much Claude quota is left?”, use bridge state and
work with the default `display` grant and read-only T3 access. The device displays the text reply
during quiet hours, when sound or volume is off, and when speech synthesis is unavailable.
Replying to a thread, answering a single pending free-text question, and starting a thread require
the device's `voice` grant and the target environment's operate credential. If that credential is
missing, use `bin/pebble t3-login --operate` for local discovery or
`bin/pebble env pair <environment> --url <url> --scope operate` for an explicitly paired environment.
The device shows the transcript and requires a hold to confirm. The bridge accepts that confirmation
once, from the same connection, and checks the grant and target again before dispatch.
The new-thread picker offers up to six projects across environments with operate credentials.
New threads run in the selected project root with the project or T3 provider defaults.

New pairings start with `display`. When older device records are migrated, paired devices also keep
`respond` if `respond.enabled` was already on. Voice mutations always require an explicit grant.
Use `bin/pebble devices revoke <id> voice` to withdraw a device's mutation grant. Reconnect the
device after changing grants so its controls reflect the current permissions.

To try recognition without a device, run `bin/pebble voice test <wav>` with a 16 kHz mono PCM16 WAV
of at most 30 seconds. It prints the transcript and intent without connecting to T3 or the bridge.
Use `--focused`, `--focused --free-text`, or `--mode <mode>` to test other intent contexts.

Voice recognition and synthesis run locally. Install-time model download is the only network
request made by the speech tools. The device sends its recording to the bridge over the existing
device connection. The bridge uses private temporary files for audio conversion and
removes them when the speech tool exits. It keeps transcripts in memory and logs confirmed actions
with their time, action and opaque task ID. T3 receives the text only when a confirmed action
submits it. Set `voice.enabled` to `false` to disable the feature.

## Troubleshooting

- **T3 offline.** Start T3 Code and check its URL. For a 401 or expired credential, run `bin/pebble t3-login` for local discovery or `bin/pebble env pair` with a fresh code for a paired environment. For a local read credential override, verify that `PEBBLE_T3_TOKEN_FILE` points to the intended profile.
- **Device cannot find the bridge.** Check that multicast is available on the LAN and port 8787 is reachable. Provision a fixed address if mDNS is blocked.
- **Device says re-pair.** Run USB or BLE provisioning again. If the token acknowledgement is lost, the bridge accepts the previous and pending tokens until the device confirms the new one.
- **Provisioning lock after a crash.** If the PID in `provision.lock` is gone and no provision command is running, remove that lock file and retry.
- **OTA address fails.** Use the device ID from `devices` or its current IP. The device needs its HTTP OTA service and a valid token.
- **Logs stay quiet.** The command waits for new `log` frames from the selected device.

The phase rules adapt T3 Code v0.1.12 source at commit `ca81b7b97a1c4b91e5ac25768d0f6629f37732fd`. See the included [T3 Code MIT license](LICENSE.t3code).
