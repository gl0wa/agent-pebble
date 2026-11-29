# AgentPebble bridge

The bridge reads T3 Code activity and provider quotas, then serves the AgentPebble v1 device protocol on `/device`. It runs on macOS or Linux with Node.js 22 or newer.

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

The bridge reads the local T3 host and port from `~/.t3/userdata/server-runtime.json`. For another T3 environment, use `bin/pebble run --t3-url https://t3.example.test` with `PEBBLE_T3_TOKEN_FILE` pointing to that environment's token. The daemon currently selects one T3 environment per process. It checks for orchestration protocol 2 and reconnects with exponential backoff after a disconnection.

Bridge files live in `~/.config/agentpebble`, or `$XDG_CONFIG_HOME/agentpebble` when set. The T3 credential defaults to `t3-token` in that directory. `PEBBLE_T3_TOKEN_FILE` overrides the location for both `run` and `t3-login`. Use a file owned by the current user with mode `0600`.

## Commands

Run these commands from `bridge/`.

| Command | Result |
| --- | --- |
| `bin/pebble run` | Start the daemon on port 8787 and advertise `_agentpebble._tcp` over mDNS. |
| `bin/pebble run --listen 127.0.0.1 --port 8787 --no-mdns` | Bind the device interface to loopback for local testing. |
| `bin/pebble run --mock test/fixtures/demo.jsonl --loop` | Replay a JSONL scenario and restart it when it ends. Without `--loop`, the daemon serves the last state after playback. |
| `bin/pebble devices` | List paired devices and show connection, focus and telemetry when available. |
| `bin/pebble provision --port <tty> --ssid <ssid> --wifi-pass-file <path> --bridge auto` | Provision over USB and save the random per-device token in `devices.json`. |
| `bin/pebble ota <device-or-host>` | Stream the ESP-IDF app image and report upload progress. The default image is `firmware/build/agentpebble.bin` in the repository. |
| `bin/pebble ota <device-or-host> --bin <path>` | Upload an app image from another build directory. |
| `bin/pebble logs <device>` | Follow new `log` frames for one registered device. |
| `bin/pebble state` | Print the current device state for debugging. |

Provisioning accepts a Wi-Fi password from `PEBBLE_WIFI_PASS` or `--wifi-pass-file`. The file takes precedence. Omit Wi-Fi or bridge settings to keep the device's current values. Use `--bridge <host>:8787` if the device cannot discover the daemon. Close other serial monitors before provisioning.

OTA accepts the registered `pebble-xxxx` ID, its `.local` hostname, or a known IP address. If only one device is registered you can supply its address directly. The bridge checks the device ID at `GET /info` before streaming the binary to `POST /ota`.

Run the development server and checks from the same directory.

```sh
npm run dev -- --mock test/fixtures/demo.jsonl
npm run typecheck
npm test
node test/smoke.mjs
npm run build
```

`npm run dev` runs the TypeScript source with tsx. `bin/pebble` uses the compiled CLI when `dist/` exists and tsx otherwise.

## Subagent activity

The shell stream supplies thread phases and lineage. At T3 Code v0.1.12, `getThreadFamily` returns the same shell rows for a family. `omitIdleSubagents` preserves live child shells, and `omitOlderSettled` trims older settled top-level threads. Native subagent activity can still be missing from the shell because its status and progress live in subagent records. The `getNativeChildWork` RPC reads Antigravity transcripts for a known child. See [the orchestration contract](https://github.com/pingdotgg/t3code/blob/v0.1.12/packages/contracts/src/orchestrationV2.ts), [the shell filters](https://github.com/pingdotgg/t3code/blob/v0.1.12/apps/server/src/orchestration-v2/ShellStream.ts), and [the native-child query](https://github.com/pingdotgg/t3code/blob/v0.1.12/apps/server/src/orchestration-v2/NativeChildWorkQuery.ts).

The bridge uses bounded `orchestration.subscribeThread` snapshots and `subagent.updated` events on the existing read-only connection. This supplies changes as they happen from the same records T3 uses for Claude-native and app-owned work, without polling snapshots. T3 registers each subscription as a viewer, which raises commit priority. The bridge keeps at most six detail subscriptions for starting, running, or waiting threads and interrupts them when those threads leave the selection. See [the WebSocket handlers](https://github.com/pingdotgg/t3code/blob/v0.1.12/apps/server/src/ws.ts), [Claude's subagent projection](https://github.com/pingdotgg/t3code/blob/v0.1.12/apps/server/src/orchestration-v2/Adapters/ClaudeAdapterV2.ts), and [the delegated-task projection](https://github.com/pingdotgg/t3code/blob/v0.1.12/apps/server/src/orchestration-v2/Orchestrator.ts).

The bridge merges detail records with any matching child shells, counts active children before applying the 24-task display cap, and gives attention and running parents priority. Observed settled subagents remain eligible for display for 60 seconds.

## Security model

T3 credentials stay on the host. The bridge keeps display fields and usage-limit windows from the shell, server-config and selected thread streams. It processes thread snapshots and events in memory and discards transcript content, subagent prompts and results, paths, provider account fields, and server settings. Request summaries and notices use generic text. Device focus is tracked per connection.

Devices authenticate by bearer token. The bridge stores their credentials in `devices.json` with mode `0600` and reloads the file for new connections and keepalive checks. Deleting a device entry revokes it. The device WebSocket and OTA HTTP traffic are plaintext on the LAN, so pair and operate on a trusted network. Use an HTTPS T3 URL when connecting across a network. The debug and log commands use a Unix socket inside the private config directory.

## Troubleshooting

- **T3 offline.** Start T3 Code and check its URL. A 401 from the ticket endpoint usually calls for renewing the session with `bin/pebble t3-login`. Verify that `PEBBLE_T3_TOKEN_FILE` points to the intended profile.
- **Device cannot find the bridge.** Check that multicast is available on the LAN and port 8787 is reachable. Provision a fixed address if mDNS is blocked.
- **Device says re-pair.** Run USB provisioning again. A lost USB reply leaves the previous and pending tokens usable until provisioning succeeds.
- **Provisioning lock after a crash.** If the PID in `provision.lock` is gone and no provision command is running, remove that lock file and retry.
- **OTA address fails.** Use the device ID from `devices` or its current IP. The device needs its HTTP OTA service and a valid token.
- **Logs stay quiet.** The command waits for new `log` frames from the selected device.

The phase rules adapt T3 Code v0.1.12 source at commit `ca81b7b97a1c4b91e5ac25768d0f6629f37732fd`. See the included [T3 Code MIT license](LICENSE.t3code).
