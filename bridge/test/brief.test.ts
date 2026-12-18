import { expect, it, vi } from "vitest";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { briefEnabled, BriefReview, prepareBrief, setBrief, startBrief } from "../src/core/brief.js";
import { validateConfig } from "../src/core/config.js";
import { StateStore } from "../src/core/state.js";
import type { TaskObservation } from "../src/adapters/adapter.js";

const time = (minutes: number) => new Date(2026, 5, 12, 10, minutes);
const now = +time(0) / 1000;
const config = validateConfig({});
const entry: TaskObservation = { updated: now, task: { id: "one", env: "desk", project: "internal",
  title: "internal", provider: "demo", model: "test", phase: "waiting_input",
  request: { kind: "question", blocking: true, id: "q", summary: "internal" } } };
function setup(tasks = [entry], online = true) {
  const store = new StateStore(() => now);
  store.apply("desk", { kind: "snapshot", tasks, envs: [{ id: "desk", name: "internal", kind: "t3", online }],
    quotas: [{ provider: "demo", label: "internal", checked: now, status: "ok",
      windows: [{ label: "internal", used: 94, kind: "weekly" }] }] });
  return store;
}
it("exposes only aggregates and fixed advice, even for parents with active children", () => {
  const store = setup([entry, { ...entry, task: { ...entry.task, id: "two", parent: "one", phase: "running" } }]);
  const brief = prepareBrief(store, now);
  expect(brief).toMatchObject({ blocked: 1, nearLimit: 1 });
  expect(JSON.stringify(brief)).not.toContain("internal");
  expect(prepareBrief(store, now + 1000).nearLimit).toBe(0);
  expect(prepareBrief(setup([entry], false), now)).toMatchObject({ blocked: 0, nearLimit: 0, offline: 1 });
});
it.each([{ snoozed: true }, { quiet: true }, { child: true }, { expiresAt: now + 1 }])("excludes %o", flags => {
  expect(prepareBrief(setup([{ ...entry, ...flags }]), now + 2).blocked).toBe(0);
});
it("waits for repeated evidence, respects quiet and disabled alerts, and sends only once", () => {
  const review = new BriefReview(), store = setup();
  const silent = validateConfig({ device: { quiet_start: "23:00", quiet_end: "11:00" } });
  for (const m of [0, 5, 10]) expect(review.review(store, config, time(m), true)).toBeUndefined();
  expect(review.review(store, silent, time(15), true)).toBeUndefined();
  expect(review.review(store, config, time(20), false)).toBeUndefined();
  expect(review.review(store, { ...config, notifications: ["info"] }, time(25), true)).toBeUndefined();
  expect(review.review(store, config, time(30), true)).toMatchObject({ level: "info", task: "one" });
  for (let m = 35; m <= 105; m += 5) expect(review.review(store, config, time(m), true)).toBeUndefined();
});
it("restarts observation after sleep and drops resolved requests", () => {
  const review = new BriefReview(), store = setup();
  for (const m of [0, 60, 65, 70]) expect(review.review(store, config, time(m), true)).toBeUndefined();
  store.apply("desk", { kind: "patch", remove: ["one"] });
  expect(review.review(store, config, time(75), true)).toBeUndefined();
});
it("is opt-in and stops reminders on the next tick", () => {
  const dir = mkdtempSync(join(tmpdir(), "brief-"));
  vi.useFakeTimers().setSystemTime(time(0));
  const publish = vi.fn(), store = setup();
  const timer = startBrief(dir, store, () => config, () => true, publish, vi.fn());
  try {
    expect(briefEnabled(dir)).toBe(false);
    vi.advanceTimersByTime(1200000);
    expect(publish).not.toHaveBeenCalled();
    setBrief(dir, "on");
    vi.advanceTimersByTime(1200000);
    expect(publish).toHaveBeenCalledOnce();
    setBrief(dir, "off");
    expect(briefEnabled(dir)).toBe(false);
  } finally { clearInterval(timer); vi.useRealTimers(); rmSync(dir, { recursive: true }); }
});
