import { spawn } from "node:child_process";
import { once } from "node:events";
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { Readable } from "node:stream";
import { expect, it } from "vitest";
import { isProvider, parseEvent } from "../src/adapters/standalone/events.js";
import { StandaloneHooks } from "../src/adapters/standalone/index.js";
import { museEvent, museRecords } from "../src/adapters/standalone/muse.js";
import { validateConfig } from "../src/core/config.js";

function item(type: string) {
  return { schema_version: 1, payload_schema_version: 1, payload_type: type,
    stream: { kind: "session", id: "session-example" },
    payload: { run_stream: { kind: "run", id: "run-example" }, prompt: "private", text: "private" } };
}

it("only accepts versioned Muse run lifecycle events and hides raw IDs and content", () => {
  for (const [type, kind] of Object.entries({ "run.lifecycle.started": "prompt", "run.terminal.failed": "fail",
    "run.terminal.completed": "complete", "run.terminal.cancelled": "interrupt" })) {
    const event = museEvent(item(type), "/invented/orchard", "/invented", true);
    expect(event).toEqual({ provider: "muse", kind, t3: true, project: "orchard", at: expect.any(Number),
      session: expect.stringMatching(/^h_[a-f0-9]{22}$/), turn: expect.stringMatching(/^h_[a-f0-9]{22}$/) });
    expect(parseEvent({ ...event, kind: "approval" })).toBeUndefined();
  }
  for (const raw of [item("task.lifecycle.failed"), item("run.output.delta"),
    { ...item("run.lifecycle.started"), schema_version: 2 }, { ...item("run.terminal.failed"), payload: {} }]) {
    expect(museEvent(raw, "/", "/", false)).toBeUndefined();
  }
  expect(isProvider("muse")).toBe(false); // No settings installer.
  expect(validateConfig({}).adapters.muse).toBe(false);
  expect(() => validateConfig({ adapters: { muse: true },
    environments: [{ id: "muse-cli", name: "Example", kind: "t3" }] })).toThrow(/standalone/);
});

it("recovers after malformed and oversized JSONL lines across chunk boundaries", async () => {
  const input = Readable.from([Buffer.from('bad\n1234567'), Buffer.from('89\n{"x":'), Buffer.from('2}\r\n{}')]);
  const items = [];
  for await (const value of museRecords(input, 8)) items.push(value);
  expect(items).toEqual([{ x: 2 }, {}]);
});

it("streams a run through the signed listener and suppresses T3 duplicates", async () => {
  const dir = mkdtempSync(join(tmpdir(), "pebble-muse-"));
  const phases: string[] = [];
  const hooks = new StandaloneHooks(dir, (source, event) => {
    if (source === "muse-cli" && event.kind === "patch") {
      for (const row of event.tasks ?? []) phases.push(row.task.phase);
    }
  }, () => {});
  try {
    await hooks.configure(validateConfig({ adapters: { muse: true, port: 0 } }).adapters);
    for (const marker of ["example", ""]) {
      const proc = spawn(process.execPath, ["--import", "tsx", "--input-type=module", "-e",
        'import { hookCommand } from "./src/cli/hook.ts"; await hookCommand(process.argv.slice(1))',
        "muse", "--config-dir", dir], { env: { ...process.env, T3CODE_THREAD_ID: marker } });
      const done = once(proc, "close");
      proc.stdin.end(["run.lifecycle.started", "run.output.delta", "run.terminal.completed"]
        .map((type) => JSON.stringify(item(type))).join("\n"));
      expect((await done)[0]).toBe(0);
      expect(phases).toEqual(marker ? [] : ["running", "completed"]);
    }
  } finally {
    await hooks.close();
    rmSync(dir, { recursive: true, force: true });
  }
});
