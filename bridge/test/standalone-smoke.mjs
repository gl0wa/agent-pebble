import assert from "node:assert/strict";
import { execFile, spawn } from "node:child_process";
import { randomBytes } from "node:crypto";
import { once } from "node:events";
import { mkdir, mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { join } from "node:path";
import { createInterface } from "node:readline";
import { fileURLToPath } from "node:url";
import { promisify } from "node:util";
import WebSocket from "ws";

const temporary = await mkdtemp("/tmp/pebble-adapter-smoke-");
const config = join(temporary, "agentpebble");
const cwd = fileURLToPath(new URL("../", import.meta.url));
const env = { PATH: process.env.PATH, HOME: temporary, XDG_CONFIG_HOME: temporary,
  CLAUDE_CONFIG_DIR: join(temporary, "claude-example"), CODEX_HOME: join(temporary, "codex-example") };
const settingsPath = { claude: join(env.CLAUDE_CONFIG_DIR, "settings.json"), codex: join(env.CODEX_HOME, "hooks.json") };
const pebble = (...args) => promisify(execFile)("./bin/pebble", args, { cwd, env, timeout: 5000 });
const device = randomBytes(16).toString("hex");
const token = randomBytes(32).toString("hex");
let bridge;
let socket;

async function hook(provider, name, session, fields = {}, markers = {}) {
  const settings = JSON.parse(await readFile(settingsPath[provider], "utf8"));
  const child = spawn("/bin/sh", ["-c", settings.hooks[name][0].hooks[0].command], {
    cwd, env: { ...env, ...markers },
  });
  const output = [];
  const stopped = once(child, "close", { signal: AbortSignal.timeout(3000) });
  child.stdout.on("data", (chunk) => output.push(chunk));
  child.stderr.on("data", (chunk) => output.push(chunk));
  child.stdin.end(JSON.stringify({ hook_event_name: name, session_id: session, cwd: "/invented/orchard", ...fields }));
  assert.equal((await stopped)[0], 0);
  assert.equal(output.length, 0);
}

function frameWhere(predicate) {
  return new Promise((resolve, reject) => {
    const timer = setTimeout(() => done(new Error("Timed out waiting for the device frame")), 5000);
    function done(error, frame) {
      clearTimeout(timer);
      socket.off("message", receive);
      socket.off("error", done);
      if (error) reject(error);
      else resolve(frame);
    }
    function receive(data) {
      const frame = JSON.parse(data.toString());
      if (predicate(frame)) done(undefined, frame);
    }
    socket.on("message", receive);
    socket.on("error", done);
  });
}

try {
  await mkdir(config, { mode: 0o700 });
  await writeFile(join(config, "devices.json"), JSON.stringify({ version: 2, bridge_id: randomBytes(16).toString("hex"), pending: [], devices: [{
    device_id: device, label: "pebble-a1b2", board: "round-demo", generation: 1,
    k_link: token, k_admin: randomBytes(32).toString("hex"), grants: ["display"],
  }] }), { mode: 0o600 });
  await writeFile(join(config, "config.json"), JSON.stringify({ environments: [],
    adapters: { claude: true, codex: true, port: 0 } }), { mode: 0o600 });
  for (const provider of ["claude", "codex"]) {
    assert.match((await pebble("adapters", "install", provider, "--dry-run")).stdout, /Would install/);
    await assert.rejects(readFile(settingsPath[provider]), { code: "ENOENT" });
    await pebble("adapters", "install", provider);
  }
  bridge = spawn("./bin/pebble", ["run", "--listen", "127.0.0.1", "--port", "0", "--no-mdns"], {
    cwd, env, stdio: ["ignore", "pipe", "inherit"],
  });
  const stopped = once(bridge, "exit");
  const startup = createInterface({ input: bridge.stdout });
  const [line] = await once(startup, "line", { signal: AbortSignal.timeout(5000) });
  startup.close();
  const port = Number(/port (\d+)$/u.exec(line)?.[1]);
  const hookPort = JSON.parse(await readFile(join(config, "hook-endpoint.json"), "utf8")).port;
  assert.ok(port && hookPort && port !== hookPort && port !== 8787 && hookPort !== 8787);

  socket = new WebSocket(`wss://127.0.0.1:${port}/device`, {
    minVersion: "TLSv1.2", maxVersion: "TLSv1.2", ciphers: "ECDHE-PSK-CHACHA20-POLY1305",
    rejectUnauthorized: false, pskCallback: () => ({ identity: device, psk: Buffer.from(token, "hex") }),
  });
  const initial = frameWhere(({ t }) => t === "state");
  socket.on("open", () => socket.send(JSON.stringify({ t: "hello", v: 1, device_id: device, gen: 1, tv: 2 })));
  assert.deepEqual((await initial).envs.map(({ id }) => id), ["claude-cli", "codex-cli"]);

  await hook("claude", "UserPromptSubmit", "outside-claude", { prompt_id: "claude-turn", prompt: "inert example" });
  await hook("codex", "UserPromptSubmit", "outside-codex", { turn_id: "codex-turn", model: "gpt-example" });
  await hook("codex", "UserPromptSubmit", "managed-codex", {}, { CODEX_INTERNAL_ORIGINATOR_OVERRIDE: "T3 Code" });
  await hook("claude", "UserPromptSubmit", "managed-claude", {}, { T3CODE_THREAD_ID: "invented-thread" });
  const running = JSON.parse((await pebble("state")).stdout);
  assert.equal(running.tasks.length, 2);
  for (const task of running.tasks) {
    assert.equal(task.phase, "running");
    assert.match(task.title, /^orchard · Session [0-9a-f]{6}$/u);
  }
  const approval = frameWhere((frame) => frame.t === "notify" && frame.kind === "needs_approval");
  await hook("claude", "Notification", "outside-claude", { prompt_id: "claude-turn", notification_type: "permission_prompt" });
  assert.equal((await approval).text, "Approval needed");
  const completion = frameWhere((frame) => frame.t === "notify" && frame.kind === "completed");
  await hook("codex", "Stop", "outside-codex", { turn_id: "codex-turn", last_assistant_message: "inert example" });
  assert.equal((await completion).text, "Task completed");

  const disabled = frameWhere((frame) => frame.t === "state" && frame.envs.length === 1);
  await pebble("config", "set", "adapters.claude", "false");
  assert.deepEqual((await disabled).envs.map(({ id }) => id), ["codex-cli"]);
  socket.close();
  bridge.kill("SIGTERM");
  assert.equal((await stopped)[0], 0);
  await hook("codex", "UserPromptSubmit", "offline-codex");
  for (const provider of ["claude", "codex"]) await pebble("adapters", "uninstall", provider);
  process.stdout.write("Standalone smoke passed on two spare ports. Both sources, notifications, dedup, reload and offline hooks verified.\n");
} finally {
  socket?.terminate();
  if (bridge && bridge.exitCode === null && bridge.signalCode === null) {
    const stopped = once(bridge, "exit");
    bridge.kill("SIGTERM");
    await stopped;
  }
  await rm(temporary, { recursive: true, force: true });
}
