import { fileURLToPath } from "node:url";
import { expect, it } from "vitest";
import type { AdapterEvent } from "../src/adapters/adapter.js";
import { ReplayAdapter } from "../src/adapters/replay.js";
import { nowSeconds } from "../src/core/protocol.js";
import type { BridgeFrame } from "../src/core/protocol.js";
import { StateStore } from "../src/core/state.js";

const fixture = fileURLToPath(new URL("fixtures/demo.jsonl", import.meta.url));

it("replays protocol JSONL into the state and forwards its notice", async () => {
  const replay = new ReplayAdapter(fixture);
  const state = new StateStore();
  const frames: BridgeFrame[] = [];
  const from = nowSeconds();
  await replay.run((event) => frames.push(...state.apply(replay.id, event)), new AbortController().signal);
  expect(state.current.tasks[0]).toMatchObject({ id: "t_demo", phase: "running" });
  expect(state.current.tasks[0]?.started).toBeGreaterThanOrEqual(from);
  expect(state.current.quotas[0]?.windows[0]?.used).toBe(34);
  expect(frames).toContainEqual(expect.objectContaining({ t: "notify", id: "n_demo" }));
});

it("resets at the start of a loop and responds to abort", async () => {
  const replay = new ReplayAdapter(fixture, true);
  const controller = new AbortController();
  const initial: AdapterEvent[] = [];
  await replay.run((event) => {
    if (event.kind === "snapshot" && event.tasks?.length === 0) initial.push(event);
    if (initial.length === 2) controller.abort();
  }, controller.signal);
  expect(initial).toHaveLength(2);
});
