import { describe, expect, it } from "vitest";
import { activeThreadIds, normaliseThreads, readProvider, readSubagent, readThread, resolvePhase } from "../src/adapters/t3/normalise.js";
import type { ThreadShell } from "../src/adapters/t3/normalise.js";
import { StateStore } from "../src/core/state.js";
import type { Phase } from "../src/core/protocol.js";

function shell(fields: Partial<ThreadShell> = {}): ThreadShell {
  return {
    id: "thread-one", projectId: "project-one", title: "Build weather station",
    providerInstanceId: "claude-personal", model: "claude-opus-5-5", status: "idle",
    updatedAt: 100, stopRequested: false, backgroundWake: false, background: [],
    pendingGuestMessageCount: 0, child: false, ...fields,
  };
}

describe("T3 phase precedence", () => {
  it.each<[Partial<ThreadShell>, Phase]>([
    [{ status: "queued" }, "queued"],
    [{ status: "preparing" }, "starting"],
    [{ status: "completed", activityRunStatus: "starting" }, "starting"],
    [{ status: "waiting" }, "running"],
    [{ status: "failed", lastErrorClass: "usage_limit" }, "limited"],
    [{ status: "failed" }, "failed"],
    [{ status: "rolled_back" }, "interrupted"],
    [{ status: "completed", stopRequested: true }, "interrupted"],
    [{ status: "completed" }, "completed"],
    [{ status: "completed", background: [{ taskId: "child", kind: "subagent", awaited: false }] }, "running"],
    [{ status: "completed", background: [{ taskId: "work", kind: "command", awaited: true }] }, "running"],
    [{ status: "completed", background: [{ taskId: "monitor", kind: "monitor", awaited: false }] }, "completed"],
    [{ status: "completed", backgroundWake: true, background: [{ taskId: "monitor", kind: "monitor", awaited: false }] }, "running"],
    [{ status: "completed", backgroundWake: true, background: [{ taskId: "pull-request-watch:example", kind: "monitor", awaited: false }] }, "completed"],
    [{ status: "running", request: { id: "r", kind: "user_input", userOnly: false, blocking: true } }, "waiting_input"],
    [{ status: "running", request: { id: "r", kind: "exec_approval", userOnly: false, blocking: true } }, "waiting_approval"],
    [{ status: "running", request: { id: "r", kind: "auth_refresh", userOnly: false, blocking: true } }, "waiting_input"],
    [{ status: "idle", pendingGuestMessageCount: 1 }, "waiting_input"],
    [{ status: "unrecognised" }, "idle"],
  ])("maps %j to %s", (fields, phase) => {
    expect(resolvePhase(shell(fields))).toBe(phase);
  });
});

it("normalises instance drivers, opaque ids, lineage, requests, and active child counts", () => {
  const parent = shell({ status: "completed", latestRunCompletedAt: 105 });
  const child = shell({
    id: "thread-two", child: true, parentId: parent.id, status: "running",
    activityRunStatus: "running", activeRunId: "run-two", activityRunStartedAt: 104,
    request: { id: "ask", kind: "exec_approval", blocking: false, userOnly: false },
  });
  const fork = shell({ id: "thread-three" });
  const normalised = normaliseThreads({
    environmentId: "test-env", env: "desk", now: 110,
    projects: new Map([[parent.projectId, "Spruce"]]),
    providers: new Map([[parent.providerInstanceId, { instance: parent.providerInstanceId, driver: "claude" }]]),
    threads: new Map([parent, child, fork].map((thread) => [thread.id, thread])),
  });
  const [top, nested, third] = normalised;
  expect(top?.task).toMatchObject({
    env: "desk", project: "Spruce", phase: "waiting_approval", provider: "claude", model: "Opus 5.5",
    request: { kind: "approval", summary: "Approval needed", blocking: false },
  });
  expect(top?.task.id).toMatch(/^t_[a-f0-9]{22}$/u);
  expect(nested?.task).toMatchObject({ parent: top?.task.id, started: 104 });
  expect(nested?.runId).toBe("run-two");
  expect(third?.task.parent).toBeUndefined();
  const store = new StateStore(() => 110);
  store.apply("desk", { kind: "snapshot", tasks: normalised, baseline: true });
  expect(store.current.tasks.find((task) => task.id === top?.task.id)?.children).toBe(1);
});

it("decodes only display fields and maps usage-limit status and timestamps", () => {
  const decoded = readThread({
    id: "thread-one", projectId: "workspace", title: "Display only", providerInstanceId: "claude",
    modelSelection: { instanceId: "claude", model: "claude-sonnet-5" },
    status: "failed", latestRunStartedAt: "2025-01-01T00:00:00Z",
    usageLimitResetAt: "2025-01-01T01:00:00Z",
    lineage: { relationshipToParent: "fork", parentThreadId: "original" },
    lastErrorClass: "usage_limit",
    latestVisibleMessage: { text: "discarded" },
    worktreePath: "/example/private",
    pendingBackgroundTasks: [{ kind: "monitor", taskId: "monitor", description: "discarded" }],
  });
  expect(decoded).toMatchObject({
    child: false, latestRunStartedAt: 1735689600, usageLimitResetAt: 1735693200,
    background: [{ kind: "monitor", taskId: "monitor", awaited: false }],
  });
  expect(decoded).not.toHaveProperty("latestVisibleMessage");
  expect(decoded).not.toHaveProperty("worktreePath");
  expect(decoded?.background[0]).not.toHaveProperty("description");
  expect(decoded?.parentId).toBeUndefined();

  const quota = readProvider({
    instanceId: "second-codex", driver: "CODEX",
    usageLimits: {
      checkedAt: "2025-01-01T00:00:00Z",
      windows: [{ kind: "session", label: "5h", usedPercent: 43.1, resetsAt: "2025-01-01T05:00:00Z" }],
      unavailable: { reason: "probeFailed", message: "discarded" }, credentialFingerprint: "discarded",
    },
  });
  expect(quota).toEqual({
    instance: "second-codex", driver: "codex",
    quota: { provider: "codex", label: "Codex", status: "stale", checked: 1735689600,
      windows: [{ kind: "session", label: "5h", used: 43.1, resets: 1735707600 }] },
  });
  expect(readProvider({
    instanceId: "codex-chat", driver: "codex",
    usageLimits: { checkedAt: "2025-01-01T00:00:00Z", unavailable: { reason: "unsupported" } },
  })?.quota).toMatchObject({ provider: "codex", status: "unavailable", windows: [] });
});

describe("providerId", () => {
  it("maps T3 driver kinds to stable protocol ids", async () => {
    const { providerId } = await import("../src/adapters/t3/normalise.js");
    expect(providerId("claudeAgent")).toBe("claude");
    expect(providerId("codex")).toBe("codex");
    expect(providerId("OpenCode")).toBe("opencode");
  });
});

it("selects at most six starting, running or waiting threads for details", () => {
  const active = Array.from({ length: 8 }, (_, index) => shell({
    id: `live-${index}`, status: index === 0 ? "starting" : "running", updatedAt: index,
  }));
  const waiting = shell({ id: "waiting", pendingGuestMessageCount: 1 });
  const approval = shell({ id: "approval", request: { id: "ask", kind: "command", userOnly: true, blocking: true } });
  const queued = shell({ id: "queued", status: "queued", updatedAt: 200 });
  const idle = shell({ id: "idle", updatedAt: 200 });
  const threads = new Map([...active, waiting, approval, queued, idle].map((thread) => [thread.id, thread]));
  expect(activeThreadIds(threads, new Set(["live-0", "live-1"]))).toEqual([
    "approval", "waiting", "live-1", "live-0", "live-7", "live-6",
  ]);
});

it.each([
  ["pending", "queued"], ["running", "running"], ["waiting", "running"], ["completed", "completed"],
  ["failed", "failed"], ["cancelled", "interrupted"], ["interrupted", "interrupted"], ["idle", "idle"],
])("maps subagent status %s to %s", (status, phase) => {
  expect(readSubagent({ id: "worker", origin: "provider_native", status }, 100)?.phase).toBe(phase);
});

it("links native and delegated work, merges shell rows, and expires settled subagents", () => {
  const parent = shell({ status: "running", background: [
    { kind: "subagent", taskId: "native-ref", awaited: false },
    { kind: "subagent", taskId: "delegate-node", childThreadId: "delegate", awaited: false },
    { kind: "subagent", taskId: "done-node", awaited: false },
  ] });
  const delegate = shell({
    id: "delegate", status: "waiting", child: true, subagent: true, parentId: parent.id, title: "Inspect sensors",
    request: { id: "question", kind: "user_input", blocking: true, userOnly: true },
  });
  const separateShell = readThread({
    id: "shell-only", title: "Check filters", status: "completed", latestRunCompletedAt: "1970-01-01T00:01:35Z",
    delegatedFrom: { environmentId: "garden-env", threadId: parent.id },
  })!;
  const nativeTitle = "🪴".repeat(30);
  const records = [
    readSubagent({
      id: "native-node", origin: "provider_native", nativeTaskRef: { nativeId: "native-ref" },
      status: "running", title: nativeTitle, driver: "claudeAgent", executedModel: "claude-sonnet-4-6",
      progress: "Checking forecast", workflow: { agents: [{ state: "completed", prompt: "discarded" }, { state: "running" }] },
      prompt: "discarded", result: "discarded",
    }, 100)!,
    readSubagent({
      id: "delegate-node", origin: "app_owned", childThreadId: delegate.id,
      status: "waiting", modelSelection: { model: "gpt-5-codex" }, driver: "codex",
    }, 100)!,
    readSubagent({
      id: "nested-node", parentNodeId: "native-node", origin: "provider_native", status: "pending", prompt: "discarded",
    }, 100)!,
    readSubagent({ id: "done-node", origin: "provider_native", status: "completed", label: "Checked soil" }, 100)!,
    readSubagent({ id: "expired-node", origin: "app_owned", status: "failed", title: "Past task" }, 20)!,
  ];
  expect(records[0]).not.toHaveProperty("prompt");
  expect(records[0]).not.toHaveProperty("result");
  expect(records[0]).not.toHaveProperty("workflow");
  const normalised = normaliseThreads({
    environmentId: "garden-env", env: "desk", projects: new Map(), providers: new Map(), now: 100,
    threads: new Map([parent, delegate, separateShell].map((item) => [item.id, item])),
    subagents: new Map([[parent.id, new Map(records.map((item) => [item.id, item]))]]),
  });
  const store = new StateStore(() => 100);
  store.apply("desk", { kind: "snapshot", tasks: normalised, baseline: true });
  const tasks = store.current.tasks;
  const top = tasks.find((task) => task.parent === undefined)!;
  const native = tasks.find((task) => task.progress)!;
  expect(tasks).toHaveLength(6);
  expect(top.children).toBe(2);
  expect(native).toMatchObject({
    parent: top.id, phase: "running", model: "Sonnet 4.6", provider: "claude", children: 1,
    progress: { done: 1, total: 2, label: "Checking forecast" },
  });
  expect(native.title).toBe("🪴".repeat(15) + "…");
  expect(tasks.find((task) => task.title === "Subagent")).toMatchObject({ parent: native.id, phase: "queued" });
  expect(tasks.filter((task) => task.title === "Inspect sensors")).toMatchObject([{
    parent: top.id, phase: "waiting_input", provider: "codex", model: "GPT 5 Codex",
    request: { kind: "question" },
  }]);
  expect(tasks.find((task) => task.title === "Check filters")).toMatchObject({ parent: top.id, phase: "completed" });
  expect(tasks.find((task) => task.title === "Checked soil")).toMatchObject({ parent: top.id, phase: "completed" });
  store.refresh(155);
  expect(store.current.tasks).toHaveLength(5);
  store.refresh(160);
  expect(store.current.tasks).toHaveLength(4);
});

it.each(["opencode", "muse"])("preserves the %s driver for a Meta Muse model", (driver) => {
  const thread = shell({ providerInstanceId: "example", model: "meta/muse-spark-1.3-contributor", status: "running" });
  const provider = readProvider({ instanceId: "example", driver })!;
  const rows = normaliseThreads({ environmentId: "example", env: "desk", now: 110,
    projects: new Map(), providers: new Map([[provider.instance, provider]]), threads: new Map([[thread.id, thread]]) });
  expect(rows[0]?.task).toMatchObject({ provider: driver, model: "muse-spark-1.3-contributor", phase: "running" });
});
