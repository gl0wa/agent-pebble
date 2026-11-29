import { chmodSync, mkdtempSync, readFileSync, readdirSync, rmSync, statSync, writeFileSync } from "node:fs";
import { request } from "node:http";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { afterEach, describe, expect, it } from "vitest";
import { normaliseHook } from "../src/adapters/standalone/events.js";
import type { HookEvent } from "../src/adapters/standalone/events.js";
import { startReceiver } from "../src/adapters/standalone/receiver.js";
import { ensureSecret, MAX_EVENT_BYTES, readSecret, SIGNATURE_HEADER, signEvent } from "../src/adapters/standalone/transport.js";
import { editHooks } from "../src/cli/adapters.js";

const cleanup: (() => void | Promise<void>)[] = [];
afterEach(async () => {
  for (const finish of cleanup.splice(0).reverse()) await finish();
});

function temporary(): string {
  const dir = mkdtempSync(join(tmpdir(), "pebble-adapter-test-"));
  cleanup.push(() => rmSync(dir, { recursive: true, force: true }));
  return dir;
}

function event() {
  return normaliseHook("codex", { hook_event_name: "SessionStart", session_id: "example-session",
    cwd: "/invented/orchard", model: "gpt-example" }, Date.now(), "/invented/example-user", {})!;
}

async function receiver() {
  const secret = Buffer.alloc(32, 0x31);
  const events: HookEvent[] = [];
  let clock = 0;
  const { server, port } = await startReceiver(0, secret, (item) => events.push(item), () => clock);
  expect(server.address()).toMatchObject({ address: "127.0.0.1" });
  cleanup.push(() => new Promise<void>((resolve) => server.close(() => resolve())));
  return { port, secret, events, tick: () => { clock += 1000; },
    signed: (body: string) => signEvent(secret, body).toString("hex"),
  };
}

function post(port: number, body: string, signature?: string, chunked = false): Promise<number> {
  return new Promise((resolve, reject) => {
    const req = request({ hostname: "127.0.0.1", port, method: "POST", path: "/hook", agent: false,
      headers: { "content-type": "application/json", ...(signature ? { [SIGNATURE_HEADER]: signature } : {}),
        ...(chunked ? {} : { "content-length": Buffer.byteLength(body) }) },
    }, (res) => {
      res.resume();
      resolve(res.statusCode!);
    });
    req.once("error", reject);
    if (chunked) {
      req.write(body.slice(0, body.length / 2));
      req.end(body.slice(body.length / 2));
    } else req.end(body);
  });
}

describe("hook endpoint", () => {
  it("requires a valid signature and rejects changed, stale, or extra fields", async () => {
    const { port, events, signed } = await receiver();
    const expected = event();
    const body = JSON.stringify(expected);
    expect(await post(port, body)).toBe(401);
    expect(await post(port, body + " ", signed(body))).toBe(401);
    for (const invalid of [JSON.stringify({ ...expected, transcript_path: "/invented/transcript" }),
      JSON.stringify({ ...expected, at: Date.now() - 60_000 }), "{"]) {
      expect(await post(port, invalid, signed(invalid))).toBe(400);
    }
    expect(events).toEqual([]);
    expect(await post(port, body, signed(body))).toBe(204);
    expect(events).toEqual([expected]);
  });

  it("rejects oversized fixed and chunked requests", async () => {
    const { port, events, signed } = await receiver();
    const body = " ".repeat(MAX_EVENT_BYTES + 1);
    expect(await post(port, body, signed(body))).toBe(413);
    expect(await post(port, body, signed(body), true)).toBe(413);
    expect(events).toEqual([]);
  });

  it("rate-limits signed events and recovers when the bucket refills", async () => {
    const { port, signed, tick } = await receiver();
    const body = JSON.stringify(event());
    const signature = signed(body);
    for (let n = 0; n < 120; n++) expect(await post(port, body, signature)).toBe(204);
    expect(await post(port, body, signature)).toBe(429);
    tick();
    expect(await post(port, body, signature)).toBe(204);
  });

  it("generates a reusable mode-0600 secret and rejects unsafe permissions", () => {
    const dir = temporary();
    const first = ensureSecret(dir);
    const path = join(dir, "hook-secret");
    expect(first).toHaveLength(32);
    expect(statSync(path).mode & 0o777).toBe(0o600);
    expect(ensureSecret(dir)).toEqual(first);
    chmodSync(path, 0o644);
    expect(() => readSecret(dir)).toThrow();
    expect(() => ensureSecret(dir)).toThrow(/private standalone/);
  });
});

describe("adapter installer", () => {
  it.each(["claude", "codex"] as const)("merges and removes only its own %s hooks", (provider) => {
    const dir = temporary();
    const path = join(dir, provider === "claude" ? "settings.json" : "hooks.json");
    const command = `'/invented/bin/node' '/invented/project/bin/pebble' hook ${provider} --config-dir '/invented/config'`;
    const groups = [{ matcher: "Bash", hooks: [{ type: "command", command: "invented-hook" }] }];
    const other = provider === "claude" ? { statusLine: { type: "command", command: "invented-status" } }
      : { description: "Invented hook configuration" };
    const original = JSON.stringify({ ...other, hooks: { PreToolUse: groups } }) + "\n";
    writeFileSync(path, original);
    expect(editHooks(path, provider, command, true)).toBe(true);
    expect(readFileSync(path, "utf8")).toBe(original);
    expect(readdirSync(dir)).toHaveLength(1);
    expect(editHooks(path, provider, command, false)).toBe(true);
    const backups = () => readdirSync(dir).filter((file) => file.endsWith(".bak"));
    const installed = readFileSync(path, "utf8");
    const settings = JSON.parse(installed);
    expect(backups()).toHaveLength(1);
    const backup = join(dir, backups()[0]!);
    expect(readFileSync(backup, "utf8")).toBe(original);
    expect(statSync(backup).mode & 0o777).toBe(0o600);
    expect(editHooks(path, provider, command, false)).toBe(false);
    expect(readFileSync(path, "utf8")).toBe(installed);
    expect(settings).toMatchObject(other);
    expect(settings.hooks.PreToolUse[0]).toEqual(groups[0]);
    expect(settings.hooks.PreToolUse[1].hooks[0]).toMatchObject({ async: true });
    expect(settings.hooks.SessionEnd[0].hooks[0].async).toBe(provider === "claude");
    const newHook = { type: "command", command: "added-after-install" };
    settings.hooks.PreToolUse[1].hooks.push(newHook);
    writeFileSync(path, JSON.stringify(settings));
    expect(editHooks(path, provider, undefined, true)).toBe(true);
    expect(editHooks(path, provider, undefined, false)).toBe(true);
    expect(JSON.parse(readFileSync(path, "utf8"))).toEqual({ ...other,
      hooks: { PreToolUse: [...groups, { hooks: [newHook] }] },
    });
    expect(backups()).toHaveLength(2);
    expect(editHooks(path, provider, undefined, false)).toBe(false);
  });
});
