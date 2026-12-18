# T3 and standalone Claude Code, Codex CLI and Meta Muse

AgentPebble can show local CLI sessions alongside T3 environments. Each enabled adapter counts toward
the device's eight-environment limit. The source IDs are `claude-cli`, `codex-cli` and `muse-cli`.
Each session becomes a task titled with its project directory basename and a short opaque session label.
The bridge adds subtasks when a tool sends a subagent lifecycle event. Standalone approvals are read-only
on the device.

## Choosing an integration

Use the T3 adapter for T3-managed sessions. It already supplies phase, requests, subagents and
any quota windows the driver reports. For OpenCode running `meta/muse-spark-1.3-contributor`,
the provider stays `opencode` and the model label is `muse-spark-1.3-contributor`. A T3 driver
identified as `muse` stays `muse`. Model selection alone does not establish a separate quota
source. No standalone OpenCode listener is installed.

For work outside T3, use the Claude and Codex hooks below or the [Muse stream](#meta-muse-code).
All three share the signed local receiver and session tracking.

## Enable or remove Claude and Codex hooks

Run these commands from `bridge/` using the same `XDG_CONFIG_HOME` as the bridge service, if it is set.

```sh
npm ci
npm run build
bin/pebble adapters install claude --dry-run
bin/pebble adapters install codex --dry-run
bin/pebble adapters install claude
bin/pebble adapters install codex
bin/pebble config set adapters.claude true
bin/pebble config set adapters.codex true
bin/pebble env list
```

An already-running bridge built before this feature needs to load the new build once. On macOS, if
its LaunchAgent already references this checkout's build, the operator can reload it with
`launchctl kickstart -k "gui/$(id -u)/dev.agentpebble.bridge"`. A bridge running the new build picks
up adapter settings live. Start new Claude Code and Codex sessions after installation. In Codex, use
`/hooks` to review and trust the new AgentPebble command definitions. Codex requires that review before
running new or changed user hooks. [Codex hook trust](https://developers.openai.com/codex/hooks#review-and-trust-hooks)

Each install or uninstall backs up the previous file, when present, beside it as
`<file>.agentpebble-<id>.bak` in mode `0600`. Dry runs report whether edits are needed without writing
files or printing settings. The installer expects regular user-owned JSON files. Run `uninstall` to
remove AgentPebble's handlers while preserving custom hooks and later settings edits. A newly created
Codex `hooks.json` can be left with an empty `hooks` object.

```sh
bin/pebble adapters uninstall claude
bin/pebble adapters uninstall codex
bin/pebble config set adapters.claude false
bin/pebble config set adapters.codex false
```

## Claude Code

The installer merges command hooks into `~/.claude/settings.json`, or `settings.json` under
`CLAUDE_CONFIG_DIR`. `SessionStart` supplies the initial model when available. `UserPromptSubmit` and
tool events mark activity. The `Notification` hook observes `permission_prompt` and `idle_prompt`.
Claude raises a permission notification after a prompt has waited about six seconds in the terminal.
`Stop`, `StopFailure`, and `SessionEnd` settle work, and `PostModelSwitch` follows model changes.
`SubagentStart` and `SubagentStop` attach child tasks to the session. Hooks run in the background.
[Claude Code hooks reference](https://code.claude.com/docs/en/hooks)

Claude's separate `statusLine` command is the documented option for a standalone quota source. Its
input can include `rate_limits.five_hour` and `rate_limits.seven_day`, each with `used_percentage`
and `resets_at`. A future opt-in status line wrapper could forward those windows while calling the
existing command. The installer leaves the status line intact, so Claude quotas currently come from
T3. [Claude Code status line data](https://code.claude.com/docs/en/statusline#available-data)

## Codex CLI

The installer merges command hooks into `$CODEX_HOME/hooks.json`, which defaults to
`~/.codex/hooks.json`. Use a current version with the lifecycle hooks documented and present in
Codex CLI 0.172.0. `SessionStart`, prompt and tool events, `PermissionRequest`, `Stop`, `Interrupt`,
`SessionEnd`, and subagent lifecycle events drive the task. Codex exposes the active model and turn
ID in its lifecycle payloads. Hooks use background execution where supported. Codex runs `SessionEnd`
synchronously, and the HTTP send has a 150 ms deadline. `notify` covers turn completion alone, so the
adapter uses lifecycle hooks for the rest of the session as well. Codex quota data continues to come
from T3. [Codex lifecycle hooks](https://developers.openai.com/codex/hooks) · [Codex `notify`](https://developers.openai.com/codex/config-reference#config-toml)

## Meta Muse Code

From `bridge/`, after building and starting the current bridge, enable the adapter once. Run the
pipeline from the directory whose basename should appear on the device. Use an absolute path to
`bin/pebble` if working elsewhere.

```sh
bin/pebble config set adapters.muse true
set -o pipefail
muse exec --provider echo --json "Example" | bin/pebble hook muse
```

The example exercises Muse Code 1.3.0 offline. For authenticated work, replace `--provider echo`
with `--provider meta`. Muse handles authentication. The observer consumes stdout silently. To
keep the original JSONL output in Bash or Zsh, use
`muse exec --provider meta --json "Example" | tee >(bin/pebble hook muse)`.
That output can contain prompts and replies. Avoid logging it. Disable with
`bin/pebble config set adapters.muse false`.

The installed 1.3.0 build reports that plugins are unavailable. This integration needs no plugin
or settings installer. It observes only explicitly piped headless runs. Interactive Muse sessions,
model labels, quotas, approvals, tool progress and child tasks are outside this stream adapter's
scope. It accepts schema and payload version 1 session records with a run ID. It maps
`run.lifecycle.started` to running and `run.terminal.completed`, `.failed` and `.cancelled` to
completed, failed and interrupted. Task failures inside a successful run are ignored. It hashes
session and run IDs locally, drops malformed records and lines over 4 MiB, and honors
`T3CODE_THREAD_ID` when deduplication is enabled. Long silent runs age to idle. A missing terminal
record leaves the last observation to age out. There is no replay or transcript scan.

## Session tracking and privacy

```json
{
  "adapters": {
    "claude": false,
    "codex": false,
    "muse": false,
    "port": 8789,
    "idleSeconds": 120,
    "expireSeconds": 3600,
    "dedupT3": true
  }
}
```

Activity and open-session completions age to `idle` after `idleSeconds`. An approval remains visible
until activity indicates it is settled or the session expires. A session that ends with active work
is marked `interrupted`. The bridge expires all sessions after `expireSeconds` without activity and
uses the same run and request notification gate as T3. The settings timeout values are in seconds,
and `expireSeconds` must exceed `idleSeconds`. Port `0` requests an ephemeral hook port for testing.

With `dedupT3` enabled, the hook command skips events from a process with `T3CODE_THREAD_ID`, Claude's
`CLAUDE_CODE_ENTRYPOINT=t3-code`, or Codex's `CODEX_INTERNAL_ORIGINATOR_OVERRIDE=T3 Code`. Claude's T3
adapter sets the thread marker in the spawned process. Codex's T3 adapter sets the originator at
app-server launch, and Codex command hooks inherit it. The bridge also checks the dedup flag on
received events. [T3 Claude launch](https://github.com/pingdotgg/t3code/blob/ca81b7b97a1c4b91e5ac25768d0f6629f37732fd/apps/server/src/orchestration-v2/Adapters/ClaudeAdapterV2.ts#L1729-L1739) · [T3 Codex launch](https://github.com/pingdotgg/t3code/blob/ca81b7b97a1c4b91e5ac25768d0f6629f37732fd/apps/server/src/provider/CodexProvider.ts#L605-L610) · [Codex hook inheritance](https://github.com/openai/codex/blob/rust-v0.172.0/codex-rs/hooks/src/engine/command_runner.rs#L488-L498)

`pebble hook claude` and `pebble hook codex` read provider JSON from stdin. They extract display
metadata and hash session, turn, and agent IDs before sending. Prompts, session titles, tool details,
assistant replies, transcript paths, and full project paths stay out of bridge event bodies, storage,
and logs. The hooks open no transcript or rollout files and exit quietly if the bridge is down.

The hook HTTP listener binds only to `127.0.0.1` on a port separate from the device WebSocket. It
checks a signature computed with a random per-install key stored as `<configDir>/hook-secret` in mode
`0600`. The receiver validates each event, limits bodies to 2 KiB, and rate-limits signed events to
40 per second with a burst of 120. Session state lives in memory and is rebuilt from incoming hooks
after a daemon restart.

## Give Meta Muse the product brief

The [owner brief](product/owner-brief.md) is a self-contained prompt with the product direction and an independent review request. For a chat session, paste only that file. For Muse Code, run the following from the repository root. This stages only the committed brief in a temporary workspace. Review it before selecting Meta.

```sh
review=$(mktemp -d)
git show HEAD:docs/product/owner-brief.md > "$review/brief.md"
cat "$review/brief.md"
(cd "$review" && muse exec --provider echo --no-session-log --disable-web-tools --prompt-file brief.md)
```

With a configured Meta login, this separate command sends the prompt to Meta and may consume provider allowance.

```sh
(cd "$review" && muse exec --provider meta --no-session-log --disable-web-tools --prompt-file brief.md)
```

Keep normal sandbox and approval settings. Decline additional tool access for this review. Disabling local session logs does not control provider retention. Do not attach raw correspondence, account exports, local configuration or the whole checkout. The optional JSON event observer described above tracks execution state. It does not transfer conversation history.
