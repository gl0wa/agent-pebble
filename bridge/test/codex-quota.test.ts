import { mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { expect, it, vi } from "vitest";
import { CODEX_QUOTA_SOURCE, CodexQuotaSource } from "../src/adapters/codex-quota.js";
import { configCommand } from "../src/cli/config.js";
import { validateConfig } from "../src/core/config.js";
import type { Quota } from "../src/core/protocol.js";
import { StateStore } from "../src/core/state.js";

async function withMockCodex(script: string, test: (command: string, marker: string) => Promise<void>) {
  const dir = await mkdtemp(join(tmpdir(), "pebble-codex-test-"));
  const command = join(dir, "codex");
  const marker = join(dir, "starts");
  try {
    await writeFile(command, `#!/usr/bin/env node
const { createInterface } = require("node:readline");
const { appendFileSync } = require("node:fs");
const marker = ${JSON.stringify(marker)};
const send = (message) => console.log(JSON.stringify(message));
const window = (usedPercent, windowDurationMins, resetsAt = 2_000_000_000) => ({ usedPercent, windowDurationMins, resetsAt });
const notify = (rateLimits) => send({ method: "account/rateLimits/updated", params: { rateLimits } });
let initialized = false;
if (process.argv[2] !== "app-server") process.exit(2);
createInterface({ input: process.stdin }).on("line", (line) => {
  const { id, method, params } = JSON.parse(line);
  if (method === "initialize" && params.clientInfo.name === "agentpebble") send({ id, result: {} });
  else if (method === "initialized") initialized = true;
  else if (method === "account/rateLimits/read" && initialized) read(id);
  else process.exit(2);
});
${script}
`, { mode: 0o700 });
    await test(command, marker);
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
}

it("initializes over stdio, uses the plan bucket, merges partial updates and polls again after an RPC error", async () => {
  await withMockCodex(`
let reads = 0;
function read(id) {
  reads++;
  if (reads === 1) {
    send({ id, result: {
      accountId: "invented-account",
      rateLimits: { primary: window(99, 300) },
      rateLimitsByLimitId: { codex: { primary: window(12, 10080), secondary: window(34, 300) } },
    } });
    notify({ limitId: "model-only", primary: window(98, 300) });
    notify({ limitId: "codex", secondary: window(35, 300) });
  } else if (reads === 2) {
    send({ id, error: { code: -32603, message: "invented private error" } });
  } else if (reads === 3) {
    notify({ limitId: "codex", primary: window(17, 10080) });
    send({ id, result: { rateLimits: { primary: window(15, 10080), secondary: null } } });
  }
}
`, async (command) => {
    const stop = new AbortController();
    const samples: Quota[] = [];
    const job = new CodexQuotaSource({ commands: [command], pollMs: 40 }).run((quota) => samples.push(quota), stop.signal);
    try {
      await vi.waitFor(() => expect(samples).toHaveLength(5));
      expect(samples[0]).toEqual({ provider: "codex", label: "Codex", status: "ok", checked: expect.any(Number), windows: [
        { kind: "weekly", label: "Week", used: 12, resets: 2_000_000_000 },
        { kind: "session", label: "5h", used: 34, resets: 2_000_000_000 },
      ] });
      expect(samples[1]?.windows.map(({ used }) => used)).toEqual([12, 35]);
      expect(samples[2]).toEqual({ ...samples[1], status: "stale" });
      expect(samples[3]?.windows.map(({ used }) => used)).toEqual([17, 35]);
      expect(samples[4]?.windows.map(({ used }) => used)).toEqual([17]);
    } finally {
      stop.abort();
      await job;
    }
  });
});

it("backs off and restarts the app server, retaining stale windows until it reconnects", async () => {
  await withMockCodex(`
const first = !require("node:fs").existsSync(marker);
appendFileSync(marker, "start\\n");
function read(id) {
  send({ id, result: { rateLimits: { primary: window(first ? 10 : 11, 300, null) } } });
  if (first) process.stdout.write("", () => process.exit(1));
}
`, async (command, marker) => {
    const stop = new AbortController();
    const samples: Quota[] = [];
    const job = new CodexQuotaSource({ commands: [command], retryMs: 15 }).run((quota) => samples.push(quota), stop.signal);
    try {
      await vi.waitFor(() => expect(samples).toHaveLength(3));
      expect(samples.map(({ status, windows }) => [status, windows[0]?.used])).toEqual([
        ["ok", 10], ["stale", 10], ["ok", 11],
      ]);
      expect(samples[1]?.checked).toBe(samples[0]?.checked);
    } finally {
      stop.abort();
      await job;
    }
    expect(await readFile(marker, "utf8")).toBe("start\nstart\n");
  });
});

it("prefers Codex windows over unavailable and picks the fresher sample when both sources have windows", () => {
  const state = new StateStore();
  const usage: Quota = { provider: "codex", label: "Codex", checked: 100, status: "ok", windows: [
    { kind: "session", label: "5h", used: 15 },
  ] };
  const t3Unavailable: Quota = { ...usage, checked: 200, status: "unavailable", windows: [] };
  const update = (source: string, quota: Quota) => state.apply(source, { kind: "patch", quotas: [quota] });
  update("t3", t3Unavailable);
  update(CODEX_QUOTA_SOURCE, { ...usage, status: "stale" });
  expect(state.current.quotas).toEqual([{ ...usage, status: "stale" }]);
  update("t3", { ...usage, checked: 99 });
  expect(state.current.quotas[0]?.status).toBe("stale");
  update("t3", { ...usage, checked: 101 });
  expect(state.current.quotas[0]).toEqual({ ...usage, checked: 101 });
  update(CODEX_QUOTA_SOURCE, { ...usage, checked: 102 });
  expect(state.current.quotas[0]?.checked).toBe(102);
  state.remove(CODEX_QUOTA_SOURCE);
  expect(state.current.quotas[0]?.checked).toBe(101);
});

it("keeps automatic Codex discovery across other config edits and accepts an explicit opt-out", async () => {
  const dir = await mkdtemp(join(tmpdir(), "pebble-quota-config-"));
  try {
    const print = vi.fn();
    await configCommand(dir, ["get", "quotas.codexAppServer"], print);
    expect(print).toHaveBeenCalledWith(expect.any(Boolean));
    await configCommand(dir, ["set", "device.volume", "40"], print);
    expect(JSON.parse(await readFile(join(dir, "config.json"), "utf8")).quotas).toEqual({});
    await configCommand(dir, ["set", "quotas.codexAppServer", "false"], print);
    await configCommand(dir, ["get", "quotas.codexAppServer"], print);
    expect(print).toHaveBeenLastCalledWith(false);
    expect(() => validateConfig({ quotas: { codexAppServer: "false" } })).toThrow(/quotas.codexAppServer/);
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
});
