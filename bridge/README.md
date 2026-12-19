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

## Browser settings

Build the bridge and its bundled settings page, then start the settings process from `bridge/`.

```sh
npm ci
npm run build
bin/pebble ui
```

The page opens at `127.0.0.1:8790`. Use `--port <number>` for another loopback port or `--print-url`
to open the session link yourself. Treat that URL as a credential until the page opens it. It can
be used once, and the session expires after 12 hours or when the settings process exits. Stop the
process with Ctrl+C. Restart it to get a new session.

The settings process works alongside `pebble run` or the installed service with the same config
directory. Overview, device telemetry, and log tail use the daemon's private local control socket.
Display and sound changes use the same config file as the CLI, and the running daemon pushes valid
updates to devices. Last-seen information is kept in memory by the daemon that observed the device.
The browser can edit offline configuration while the daemon is stopped.

Device enrollment still requires USB. For OTA, select a signed ESP firmware `.bin` for the
registered device's board. The bridge accepts at most 16 MiB and sends the bytes through the
authenticated management client. For crash decoding, upload the matching firmware `.elf` (up to
64 MiB). The bridge uses its installed ESP-IDF addr2line and removes the temporary upload.
Voice setup uses the configured Whisper model and needs `whisper-cli` installed on the bridge host.

The browser receives credential presence indicators. Pairing codes go in the pairing request body.
Settings mutations append action and outcome records to private `ui-audit.jsonl` in the config
directory. Adapter hook changes and experimental linked import require confirmation in the page.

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
`PEBBLE_T3_TOKEN_FILE` is set. Non-loopback T3 connections require HTTPS. Loopback HTTP
also works for a local tunnel.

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

For remote access, see the [private gateway guide](../docs/gateway.md). The optional v2 listener
uses TCP 8790. Build the standalone relay with `npm run build:gateway`.

| Command | Result |
| --- | --- |
| `bin/pebble run` | Start the daemon on port 8787 and advertise `_agentpebble._tcp` over mDNS. |
| `bin/pebble run --listen 127.0.0.1 --port 8787 --no-mdns` | Bind the device interface to loopback for local testing. |
| `bin/pebble run --mock test/fixtures/demo.jsonl --loop` | Replay a JSONL scenario and restart it when it ends. Without `--loop`, the daemon serves the last state after playback. |
| `bin/pebble ui [--port <number>] [--print-url]` | Open local browser settings on a separate loopback port. |
| `bin/pebble env pair <id> --url <url> [--scope read\|operate] [--name <name>] [--code-file <path>]` | Pair or renew the setup for one T3 environment and one scope. |
| `bin/pebble adapters install\|uninstall claude\|codex [--dry-run]` | Add or remove AgentPebble's standalone CLI hooks. |
| `bin/pebble voice setup` | Download and verify the configured Whisper model. |
| `bin/pebble voice test <wav>` | Transcribe a WAV locally and print the detected intent. |
| `bin/pebble devices` | List paired devices and their grants, plus connection, focus and telemetry when available. |
| `bin/pebble devices grant\|revoke <id> voice\|respond` | Manage a paired device's action grants. |
| `bin/pebble devices rename <id> <label>` | Change the bridge label of a v2 device. |
| `bin/pebble devices revoke <id>` | Remove a device's registration and reject its existing credentials. |
| `bin/pebble enroll --port <tty>` | Enroll or rotate a v2 device over USB. Optional `--bridge <host>:8787` sets a fixed bridge address. |
| `bin/pebble provision --port <tty> --ssid <ssid> --wifi-pass-file <path>` | Set Wi-Fi over USB. |
| `bin/pebble wifi add --port <tty> --ssid <ssid> --wifi-pass-file <path>` | Save or update a [Wi-Fi profile](../docs/provisioning.md#home-and-hotspot) over USB. |
| `bin/pebble wifi remove --port <tty> --ssid <ssid>` | Delete one saved network while keeping enrollment. |
| `bin/pebble provision --ble --ssid <ssid> --wifi-pass-file <path>` | Set Wi-Fi over Bluetooth LE using the PIN on the device. |
| `bin/pebble ota <device-or-host> [--bin <path>]` | Upload a signed app image and report progress. The default is `firmware/build/agentpebble.bin`. |
| `bin/pebble info <device-or-host>` | Read authenticated firmware and device status. |
| `bin/pebble reboot <device-or-host>` | Send an authenticated reboot request. |
| `bin/pebble keys init\|path` | Create the signing key or print its path. Repeating `init` preserves the existing key. |
| `bin/pebble logs <device> [--level W] [--tag wifi] [--since 5m]` | Follow device logs with optional minimum level, exact tag, and replay. |
| `bin/pebble crashes [--decode --elf <path>]` | List stored crash reports, with optional address decoding. |
| `bin/pebble state` | Print the current device state for debugging. |

USB enrollment sends fresh link and administration keys and stages the new generation in
`devices.json`. The bridge promotes it after receiving a matching device ID and generation over USB.
If the acknowledgement is lost, retry with the same port and options. Close any serial monitor
before running the command. For a first enrollment, `--bridge auto` enables mDNS discovery. Passing
`--bridge <host>:8787` selects a fixed address. If omitted, enrollment uses the existing bridge
address or automatic discovery when no address is configured.

Enrollment and provisioning accept a Wi-Fi password from `PEBBLE_WIFI_PASS` or
`--wifi-pass-file`, with the file taking precedence. Omit the Wi-Fi options when enrolling a device
with working Wi-Fi. For BLE, enter provisioning mode and use the PIN displayed with
`PROV_pebble-xxxx`. The CLI reads the PIN without echoing it, or from `--pin-file` if supplied.
Use `--device pebble-xxxx` if several devices advertise. BLE requires `--ssid` and the optional
`@stoprocent/noble` dependency. On macOS, enable Bluetooth access for the terminal app running the CLI.

Management commands accept the registered device ID, a unique label, or a hostname or IP with an
optional port. For a registered ID, the CLI uses the live session's peer address first and falls
back to mDNS. The CLI authenticates the device before sending an upload and checks the signed
response. Use `--allow-downgrade` only on eligible v2 development firmware. Use
`ota --legacy-v1` only for the initial migration upload to a registered v1 device.
See the [v1 migration commands](../docs/security-design.md#migration-from-v1).

The bridge uses TLS v2 by default. For a temporary migration bridge, use
`bin/pebble run --legacy-v1 --legacy-device <pebble-xxxx>`. Repeat `--legacy-device` to include
additional registered v1 devices. Legacy registrations carry no respond or voice grants.

Run the development server and checks from the same directory.

```sh
npm run dev -- --mock test/fixtures/demo.jsonl
npm run typecheck
npm test
node test/smoke.mjs
node test/standalone-smoke.mjs
npm run build
```

`npm run dev` runs the TypeScript source with tsx. `bin/pebble` uses the compiled CLI when
`dist/` exists and tsx otherwise.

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
from exactly the crashing firmware build. The bridge keeps up to eight reports per device and 64 total.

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

T3 credentials stay on the host. The bridge projects task status, quotas and bounded request
context. It redacts home paths, tokens, credential URLs and email addresses in the request
projection. Device focus is tracked per connection.

Devices authenticate with their USB-enrolled TLS PSK. The bridge checks the registry on admission
and when processing live traffic. Deleting an entry revokes the device's session. The private
`devices.json` has mode `0600` and is replaced atomically. HTTP management uses a separate HMAC
key. Its payloads remain visible on the LAN. Non-loopback T3 URLs require HTTPS. The local debug
and log commands use a Unix socket in the private config directory.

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
and consumes the single-use offer before dispatching. Offers expire after 120 seconds or when
the request context changes. Approvals offer Approve once and Deny when the bridge can show
the full scope. Session-wide and always-allow approvals stay in T3.
Questions can offer up to four choices from one single-select prompt. Voice can answer a single
free-text question. Multi-select, multi-question and user-only requests remain in T3. A parent that displays a child's pending
request exposes it as a status indicator, while answering uses the child task's card. Options depend
on the bounded thread-detail subscriptions described above. The bridge rate-limits requests and
writes an audit line with opaque task and option IDs to stderr. The host notification reports
the action and outcome.

To disable responding, set `respond.enabled` to `false`. Removing the operate token file also removes
the bridge's ability to dispatch. Use `t3 auth session list` and `t3 auth session revoke` to revoke
the server credential.

## Voice

### Optional local English voices

The default speaker is `system`. To try [Kokoro](https://huggingface.co/onnx-community/Kokoro-82M-v1.0-ONNX), run these commands from `bridge/` with the updated bridge. The optional package uses a separate lockfile. Setup downloads the quantized model (about 92 MB) and tokenizer.

```sh
npm ci --prefix neural --ignore-scripts
npm run setup --prefix neural
bin/pebble config set voice.speaker af_heart
```

Choose `af_heart` (US), `bf_emma` or `bm_george` (UK). Restore the original speaker with `bin/pebble config set voice.speaker system`. The bridge reads this setting live. Run setup again if you reinstall the optional dependencies. The worker loads locally, disables remote model loading during synthesis and exits after 90 seconds idle. The first reply can take longer. If synthesis fails, the text stays on screen.

For a listening check, short-press the upper-right Waveshare key on Home, ask “What’s running?” and pause. Compare a second turn while the model is warm. Playback sends a short lead into the device buffer to absorb Wi-Fi jitter.

New voice tasks check T3’s advertised model list at confirmation. If the selected model is missing from a populated catalog, choose an available model in T3’s project or global defaults and try again. The bridge never silently substitutes a different model. A server with no catalog can still reject a launch.

To allow Codex for new voice tasks when OpenCode no longer offers `meta/muse-spark-1.3-contributor`, use `bin/pebble config set voice.museFallback codex`. The bridge requires an authenticated, ready Codex instance with an advertised default model. It reports the switch in the result. Existing threads and unrelated models keep their provider. Restore the default with `bin/pebble config set voice.museFallback off`.

### Recognition and permissions

Install whisper.cpp and run the setup command from `bridge/`. On macOS the Homebrew package
installs `whisper-cli`. On Linux, put the upstream `whisper-cli` executable on the bridge's
`PATH`. Install `espeak-ng` on Linux for spoken status replies. macOS uses `say` to generate 16 kHz PCM directly.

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
once, from the same connection and within 120 seconds. It checks the offer, grant and target again
before dispatch.
The new-thread picker offers up to six projects across environments with operate credentials.
New threads run in the selected project root with the project or T3 provider defaults.

New pairings start with `display`. Grant `respond` or `voice` explicitly after migrating from v1.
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
- **Device cannot find the bridge.** Check that multicast is available on the LAN and port 8787 is reachable. Use `enroll --bridge <host>:8787` to set a fixed address if mDNS is blocked.
- **Device says re-pair.** Run `enroll --port <tty>`. If the acknowledgement was lost, rerun the same command to retry the pending generation.
- **USB console times out on macOS.** Use the device's `/dev/cu.usbmodem…` callout port and close any serial monitor or flasher before retrying. USB enrollment and provisioning use macOS's `/bin/stty` and direct TTY reads to work around a SerialPort 13 read stall on Node 26. [Upstream report](https://github.com/serialport/node-serialport/issues/3151)
- **Registry lock after a crash.** If all enrollment and device grant commands have exited, remove a leftover `devices.lock` in the config directory and retry.
- **OTA address fails.** Use the device ID from `devices` or its current IP. Check that the management HTTP port is reachable and that the device is enrolled with this bridge.
- **Logs stay quiet.** The command waits for new `log` frames from the selected device.

The phase rules adapt T3 Code v0.1.12 source at commit `ca81b7b97a1c4b91e5ac25768d0f6629f37732fd`. See the included [T3 Code MIT license](LICENSE.t3code).

## Proactive review

Run `bin/pebble brief` for current counts and suggested next steps over the private local control socket. It works independently of reminders. The brief covers the bridge's projected task snapshot, recent failures within an hour, offline sources and fresh quota readings at 90% or above. It excludes task text and identifiers. An offline source makes coverage incomplete.

Use `bin/pebble brief on` to opt in on this host and `bin/pebble brief off` to stop. No service restart is needed on an updated bridge. This setting lives in a private file alongside bridge configuration. The production bridge samples every five minutes. It can send an informational reminder to connected devices after the same blocking request remains visible for 15 minutes. It skips snoozed, quiet, child, expired and offline work. It checks notification preferences and local quiet hours, and only reminds between 08:00 and 20:00 host time. Ordinary task notifications are independent.

Each continuously observed request gets one reminder, with an overall one-hour cooldown. The observation history is in memory. Restarting the process, turning review off for a full tick, or a request disappearing can start a new observation period. No email, calendar, external model or hosted account is needed. A separate scheduled agent can use the command before preparing work. The [owner brief](../docs/product/owner-brief.md) explains the product direction.

### Companion and selected-light preview

The bridge-only [voice preview](../docs/voice-preview.md) adds bounded multi-environment T3 context,
opt-in Home Assistant light state/control, and `pebble voice diagnose` for read-only integration checks.
Home Assistant configuration is private and separate from provider settings; immediate spoken changes
require a separate enable flag plus the device voice grant. This is not a native Mac installer.
