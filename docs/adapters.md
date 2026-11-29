# Standalone Claude Code and Codex CLI

AgentPebble can show local CLI sessions alongside T3 environments. Each enabled adapter counts toward
the device's eight-environment limit. The bridge uses `claude-cli` and `codex-cli` as the source IDs.
Each session becomes a task titled with its project directory basename and a short opaque session label.
The bridge adds subtasks when a tool sends a subagent lifecycle event. Standalone approvals are read-only
on the device.

## Enable or remove hooks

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

## Session tracking and privacy

```json
{
  "adapters": {
    "claude": false,
    "codex": false,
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
