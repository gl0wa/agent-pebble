import { expect, it } from "vitest";
import type { TaskObservation } from "../src/adapters/adapter.js";
import { truncate } from "../src/core/limits.js";
import { FRAME_BYTES, jsonBytes, STATE_BYTES } from "../src/core/protocol.js";
import type { Env, Phase, Quota } from "../src/core/protocol.js";
import { StateStore } from "../src/core/state.js";

const now = 100_000;
const env: Env = { id: "desk", name: "Desk", online: true, kind: "t3" };

function observation(id: string, phase: Phase, updated = now): TaskObservation {
  return { task: { id, phase, env: env.id, title: "Water garden", project: "Botany", provider: "claude", model: "Opus" }, updated };
}

it("deduplicates run outcomes and request ids across snapshot refreshes and new queued runs", () => {
  const state = new StateStore(() => now);
  const task = observation("first", "running");
  const apply = (observation: TaskObservation, source = "desk") =>
    state.apply(source, { kind: "patch", tasks: [observation] }).filter((frame) => frame.t === "notify");
  state.apply("desk", { kind: "snapshot", tasks: [task], baseline: true });
  const approval = { ...observation("first", "waiting_approval"), requestId: "request-a", runId: "run-a" };
  expect(apply(approval)).toMatchObject([{ kind: "needs_approval" }]);
  expect(apply({ ...approval, runId: "queued-run" })).toEqual([]);
  expect(apply({ ...approval, requestId: "request-b" })).toMatchObject([{ kind: "needs_approval" }]);
  const done = { ...observation("first", "completed"), runId: "run-a" };
  expect(apply(done)).toMatchObject([{ kind: "completed" }]);
  expect(apply(done)).toEqual([]);
  expect(apply({ ...done, runId: "run-b" })).toMatchObject([{ kind: "completed" }]);
  expect(apply({ ...done, snoozed: true, runId: "run-c" })).toEqual([]);
  expect(apply({ ...done, child: true, runId: "child-run" })).toEqual([]);
  expect(apply({ ...done, runId: "run-a" }, "devbox")).toMatchObject([{ kind: "completed" }]);
});

it("seeds historical keys without playing startup notifications and reports new failures", () => {
  const state = new StateStore(() => now);
  const finished = { ...observation("first", "completed"), runId: "run-a" };
  const initial = state.apply("desk", { kind: "snapshot", tasks: [finished], baseline: true });
  expect(initial.some((frame) => frame.t === "notify")).toBe(false);
  expect(state.apply("desk", { kind: "snapshot", tasks: [finished] })).toEqual([]);
  const failed = { ...observation("first", "failed"), runId: "run-b" };
  expect(state.apply("desk", { kind: "patch", tasks: [failed] }).at(-1)).toMatchObject({ t: "notify", kind: "failed" });
});

it("orders attention first and retains eight recent settled tasks for no longer than 24 hours", () => {
  const state = new StateStore(() => now);
  const completed = Array.from({ length: 10 }, (_, i) => observation(`done-${i}`, "completed", now - i));
  state.apply("desk", {
    kind: "snapshot", envs: [env], tasks: [
      observation("running", "running"), observation("approval", "waiting_approval"),
      observation("failed", "failed"), observation("expired", "failed", 1000), ...completed,
    ],
  });
  expect(state.current.tasks.map((task) => task.id)).toEqual([
    "approval", "failed", "running", ...completed.slice(0, 7).map(({ task }) => task.id),
  ]);
  state.refresh(now + 86_401);
  expect(state.current.tasks.map((task) => task.id)).toEqual(["approval", "running"]);
});

it("enforces caps and UTF-8 field lengths even when JSON escapes inflate the state", () => {
  expect(truncate("ab🧪xyz", 8)).toBe("ab…");
  expect(truncate("ab🧪xyz", 9)).toBe("ab🧪xyz");
  const state = new StateStore(() => now);
  const big = '"\\🧪'.repeat(80);
  const tasks = Array.from({ length: 30 }, (_, i) => {
    const row = observation(`test-${i}-${big}`, i === 29 ? "waiting_input" : "running");
    Object.assign(row.task, {
      title: big, project: big, provider: big, model: big,
      request: { id: big, kind: "question", summary: big, blocking: true },
      progress: { label: big, done: 3 },
    });
    return row;
  });
  const quotas: Quota[] = Array.from({ length: 10 }, (_, i) => ({
    provider: `driver-${i}`, label: big, status: "ok", checked: now,
    windows: Array.from({ length: 7 }, () => ({ kind: "weekly", label: big, used: 125.7 })),
  }));
  const frames = state.apply("desk", {
    kind: "snapshot", tasks, quotas,
    envs: [env, ...Array.from({ length: 10 }, (_, i) => ({ ...env, id: `env-${i}`, name: big }))],
  });
  expect(state.current.envs).toHaveLength(8);
  expect(state.current.quotas).toHaveLength(8);
  expect(state.current.quotas.every((quota) => quota.windows.length === 4 && quota.windows[0]?.used === 100)).toBe(true);
  expect(state.current.tasks.length).toBeGreaterThan(0);
  expect(state.current.tasks.length).toBeLessThan(24);
  const task = state.current.tasks[0]!;
  expect(task.phase).toBe("waiting_input");
  const fields = [[task.id, 24], [task.title, 64], [task.project, 32], [task.provider, 16],
    [task.model, 24], [task.request?.summary, 96], [task.progress?.label, 32]] as const;
  for (const [field, cap] of fields) {
    expect(Buffer.byteLength(field ?? "")).toBeLessThanOrEqual(cap);
    expect(field).toMatch(/…$/u);
    expect(field).not.toContain("�");
  }
  expect(jsonBytes(state.current)).toBeLessThanOrEqual(STATE_BYTES);
  expect(frames.every((frame) => jsonBytes(frame) <= FRAME_BYTES)).toBe(true);

  state.apply("desk", { kind: "snapshot", tasks: Array.from({ length: 30 }, (_, i) => observation(`t-${i}`, "running")), quotas: [] });
  expect(state.current.tasks).toHaveLength(24);
});

it("uses deltas while order stays stable and sends a full state when an update changes order", () => {
  const state = new StateStore(() => now);
  const a = observation("a", "running");
  const b = observation("b", "running");
  expect(state.apply("desk", { kind: "patch", tasks: [a, b] }).map((frame) => frame.t)).toEqual(["task", "task"]);
  expect(state.apply("desk", {
    kind: "patch", tasks: [{ ...b, task: { ...b.task, phase: "waiting_input" } }],
  })).toMatchObject([{ t: "state", seq: 3, tasks: [{ id: "b" }, { id: "a" }] }]);
  expect(state.apply("desk", { kind: "patch", remove: ["b"] })).toEqual([{ t: "task.del", seq: 4, id: "b" }]);
});

it("keeps attention and running parents ahead of children when the task list fills up", () => {
  const state = new StateStore(() => now);
  const parents = Array.from({ length: 6 }, (_, index) => observation(`parent-${index}`, "running", now - 20));
  const children = Array.from({ length: 30 }, (_, index) => {
    const child = observation(`child-${index}`, "running", now - index);
    child.task.parent = parents[index % parents.length]!.task.id;
    return child;
  });
  const grandchild = observation("grandchild", "running", now);
  grandchild.task.parent = children[0]!.task.id;
  const failure = observation("failure", "failed");
  const attention = observation("attention", "waiting_approval");
  state.apply("desk", { kind: "snapshot", tasks: [...children, grandchild, ...parents, failure, attention] });
  const visible = state.current.tasks;
  expect(visible).toHaveLength(24);
  expect(visible.slice(0, 8).map((task) => task.id)).toEqual([
    "attention", "failure", ...parents.map(({ task }) => task.id),
  ]);
  expect(visible.slice(2, 8).map((task) => task.children)).toEqual([5, 5, 5, 5, 5, 5]);
  expect(visible.filter((task) => task.parent)).toHaveLength(16);
  expect(visible.find((task) => task.id === "child-0")?.children).toBe(1);
  expect(visible.some((task) => task.id === "grandchild")).toBe(false);
});
