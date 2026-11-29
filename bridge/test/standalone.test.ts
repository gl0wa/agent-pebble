import { describe, expect, it } from "vitest";
import { normaliseHook, parseEvent } from "../src/adapters/standalone/events.js";
import type { HookEvent, Provider } from "../src/adapters/standalone/events.js";
import { StandaloneSessions } from "../src/adapters/standalone/sessions.js";
import { validateConfig } from "../src/core/config.js";
import type { BridgeFrame } from "../src/core/protocol.js";
import { StateStore } from "../src/core/state.js";

function hook(provider: Provider, name: string, data: Record<string, unknown> = {}, env: NodeJS.ProcessEnv = {}, at = 1000) {
  return normaliseHook(provider, { session_id: "example-session", cwd: "/invented/orchard",
    hook_event_name: name, ...data }, at, "/invented/example-user", env);
}

const options = { idleSeconds: 10, expireSeconds: 60, dedupT3: true };

function observed(provider: Provider) {
  let now = 100;
  let at = 100_000;
  const frames: BridgeFrame[] = [];
  const state = new StateStore(() => now);
  const adapter = new StandaloneSessions(provider, (event) => frames.push(...state.apply(provider, event)));
  return { state, frames, adapter,
    send(name: string, data?: Record<string, unknown>, env?: NodeJS.ProcessEnv) {
      const event = hook(provider, name, data, env, ++at);
      expect(event).toBeDefined();
      adapter.observe(event!, now, options);
      return event!;
    },
    sweep(seconds: number) {
      now += seconds;
      adapter.sweep(now, options);
    },
  };
}

describe("standalone hooks", () => {
  it("extracts only bounded display metadata and never includes raw content or paths", () => {
    const event = hook("claude", "SessionStart", { model: "claude-example-5", session_title: "invented-title",
      prompt_id: "example-prompt", transcript_path: "/invented/trace", prompt: "invented prompt",
      last_assistant_message: "invented answer", tool_input: { command: "invented command" },
    }, { CLAUDE_PROJECT_DIR: "/invented/greenhouse" });
    expect(event).toEqual({ provider: "claude", kind: "start", project: "greenhouse", model: "claude-example-5",
      session: expect.stringMatching(/^h_/), turn: expect.stringMatching(/^h_/), at: 1000, t3: false });
    expect(JSON.stringify(event)).not.toMatch(/invented|example-session|example-prompt/);
    expect(hook("codex", "SessionStart", { cwd: "/invented/example-user" })?.project).toBe("Workspace");
    expect(hook("codex", "SessionStart", { cwd: "/invented/🌿" + "á".repeat(50) })?.project).toMatch(/…$/u);
    expect(hook("claude", "Notification", { notification_type: "auth_success" })).toBeUndefined();
    expect(hook("codex", "AfterAgent")).toBeUndefined();
    expect(parseEvent({ ...event, prompt: "invented" })).toBeUndefined();
    expect(parseEvent({ ...event, project: "/invented/path" })).toBeUndefined();
  });

  it("maps Claude phases and deduplicates requests and completed runs", () => {
    const { state, frames, send } = observed("claude");
    const turn = { prompt_id: "turn-a" };
    send("SessionStart", { model: "claude-example-5" });
    expect(state.current.tasks[0]).toMatchObject({ phase: "idle", env: "claude-cli", provider: "claude",
      title: expect.stringMatching(/^orchard · Session [0-9a-f]{6}$/u) });
    send("UserPromptSubmit", turn);
    send("PreToolUse", turn);
    expect(state.current.tasks[0]?.phase).toBe("running");
    const approval = { ...turn, notification_type: "permission_prompt", message: "invented detail" };
    send("Notification", approval);
    const request = state.current.tasks[0]?.request;
    send("Notification", approval);
    send("PreToolUse", turn);
    expect(state.current.tasks[0]?.request).toEqual(request);
    expect(request).toEqual({ id: expect.stringMatching(/^r_/), kind: "approval", blocking: true, summary: "Approval needed" });
    send("PostToolUseFailure", turn);
    expect(state.current.tasks[0]?.request).toBeUndefined();
    expect(state.current.tasks[0]?.phase).toBe("running");
    send("Notification", approval);
    expect(state.current.tasks[0]?.request?.id).not.toEqual(request?.id);
    send("Stop", turn);
    send("Stop", turn);
    send("PostToolUse", turn);
    expect(state.current.tasks[0]?.phase).toBe("completed");
    expect(frames.filter((frame) => frame.t === "notify").map((frame) => frame.kind))
      .toEqual(["needs_approval", "needs_approval", "completed"]);
    send("Notification", { ...turn, notification_type: "idle_prompt" });
    expect(state.current.tasks[0]?.phase).toBe("idle");
    send("PostModelSwitch", { to_model: "claude-example-6" });
    expect(state.current.tasks[0]?.model).toBe("claude-example-6");
  });

  it("handles Codex turns, child tasks, late hooks, and session end", () => {
    const { state, frames, adapter, send } = observed("codex");
    const first = { turn_id: "turn-a", model: "gpt-example" };
    const second = { turn_id: "turn-b", model: "gpt-example" };
    const user = send("UserPromptSubmit", first);
    const lateStart = hook("codex", "SessionStart", { model: "old-model" }, {}, user.at - 1)!;
    adapter.observe(lateStart, 100, options);
    expect(state.current.tasks[0]).toMatchObject({ phase: "running", model: "gpt-example" });
    send("SessionStart", { source: "compact", model: "gpt-example" });
    send("PermissionRequest", first);
    send("PermissionRequest", first);
    expect(state.current.tasks[0]?.phase).toBe("waiting_approval");
    send("PostToolUse", first);
    send("SubagentStart", { ...first, agent_id: "agent-example" });
    const parent = state.current.tasks.find((task) => !task.parent)!;
    expect(parent.children).toBe(1);
    expect(state.current.tasks.find((task) => task.parent)).toMatchObject({ parent: parent.id, phase: "running" });
    send("SubagentStop", { ...first, agent_id: "agent-example" });
    send("Stop", first);
    send("UserPromptSubmit", second);
    send("Stop", first);
    expect(state.current.tasks.find(({ id }) => id === parent.id)?.phase).toBe("running");
    send("SessionEnd");
    send("PostToolUse", second);
    expect(state.current.tasks).toMatchObject([{ id: parent.id, phase: "interrupted" }]);
    send("SessionStart", { source: "resume" });
    expect(state.current.tasks[0]?.phase).toBe("idle");
    expect(frames.filter((frame) => frame.t === "notify").map((frame) => frame.kind)).toEqual(["needs_approval", "completed"]);
  });

  it("ages inactive sessions to idle and expires both idle tasks and pending approvals", () => {
    const { state, sweep, send } = observed("codex");
    send("UserPromptSubmit", { turn_id: "turn-a" });
    send("Stop", { turn_id: "turn-a" });
    send("PermissionRequest", { session_id: "another-session" });
    sweep(10);
    expect(state.current.tasks.map(({ phase }) => phase)).toEqual(["waiting_approval", "idle"]);
    sweep(50);
    expect(state.current.tasks).toEqual([]);
  });

  it("projects standalone and T3 observations together", () => {
    const { state, send } = observed("claude");
    state.apply("t3-test", { kind: "snapshot", envs: [{ id: "t3-test", name: "Example T3", kind: "t3", online: true }],
      tasks: [{ updated: 100, task: { id: "t_example", env: "t3-test", title: "Example T3 task", project: "garden",
        provider: "claude", model: "claude-example", phase: "running" } }],
    });
    send("UserPromptSubmit");
    expect(state.current.envs.map(({ id }) => id)).toEqual(["claude-cli", "t3-test"]);
    expect(state.current.tasks.map(({ env }) => env).sort()).toEqual(["claude-cli", "t3-test"]);
  });

  it.each([
    ["claude", { T3CODE_THREAD_ID: "example-thread" }],
    ["claude", { CLAUDE_CODE_ENTRYPOINT: "t3-code" }],
    ["codex", { CODEX_INTERNAL_ORIGINATOR_OVERRIDE: "T3 Code" }],
  ] as const)("deduplicates T3-launched %s by the launch marker", (provider, env) => {
    const { state, adapter, send } = observed(provider);
    const event: HookEvent = send("UserPromptSubmit", {}, env);
    expect(event.t3).toBe(true);
    expect(state.current.tasks).toEqual([]);
    adapter.observe(event, 100, { ...options, dedupT3: false });
    expect(state.current.tasks[0]?.phase).toBe("running");
    adapter.sweep(100, options, true);
    expect(state.current.tasks).toEqual([]);
  });

  it("validates adapter flags, separate port, timeouts and shared environment capacity", () => {
    expect(validateConfig({}).adapters).toMatchObject({ claude: false, codex: false, dedupT3: true, port: 8789 });
    expect(() => validateConfig({ adapters: { port: 8787 } })).toThrow(/separate/);
    expect(() => validateConfig({ adapters: { idleSeconds: 20, expireSeconds: 10 } })).toThrow(/expireSeconds/);
    expect(() => validateConfig({ adapters: { claude: "yes" } })).toThrow(/adapters.claude/);
    expect(() => validateConfig({ adapters: { codex: true }, environments: [
      { id: "codex-cli", name: "Example", kind: "t3" },
    ] })).toThrow(/standalone adapter/);
    const environments = Array.from({ length: 7 }, (_, n) => ({ id: `t3-${n}`, name: "Example", kind: "t3",
      url: `https://host-${n}.example.test` }));
    expect(() => validateConfig({ adapters: { claude: true, codex: true }, environments })).toThrow(/eight/);
  });
});
