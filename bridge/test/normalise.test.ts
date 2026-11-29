import { describe, expect, it } from "vitest";
import { normaliseThreads, readProvider, readThread, resolvePhase } from "../src/adapters/t3/normalise.js";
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
});

describe("providerId", () => {
  it("maps T3 driver kinds to stable protocol ids", async () => {
    const { providerId } = await import("../src/adapters/t3/normalise.js");
    expect(providerId("claudeAgent")).toBe("claude");
    expect(providerId("codex")).toBe("codex");
    expect(providerId("OpenCode")).toBe("opencode");
  });
});
