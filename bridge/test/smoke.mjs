import assert from "node:assert/strict";
import { execFile, spawn } from "node:child_process";
import { randomBytes } from "node:crypto";
import { once } from "node:events";
import { mkdir, mkdtemp, rm, writeFile } from "node:fs/promises";
import { join } from "node:path";
import { createInterface } from "node:readline";
import { fileURLToPath } from "node:url";
import { promisify } from "node:util";
import WebSocket from "ws";

const temporary = await mkdtemp("/tmp/pebble-smoke-");
const config = join(temporary, "agentpebble");
const token = randomBytes(32).toString("hex");
const device = randomBytes(16).toString("hex");
const cwd = fileURLToPath(new URL("../", import.meta.url));
const env = { ...process.env, XDG_CONFIG_HOME: temporary };
const pebble = (...args) => promisify(execFile)("./bin/pebble", args, { cwd, env, timeout: 5000 });
let bridge;
let socket;
try {
  await mkdir(config, { mode: 0o700 });
  await writeFile(join(config, "devices.json"), JSON.stringify({ version: 2, bridge_id: randomBytes(16).toString("hex"), pending: [], devices: [{
    device_id: device, label: "pebble-a1b2", board: "round-demo", generation: 1,
    k_link: token, k_admin: randomBytes(32).toString("hex"), grants: ["display"],
  }] }), { mode: 0o600 });
  bridge = spawn("./bin/pebble", ["run", "--mock", "test/fixtures/demo.jsonl",
    "--listen", "127.0.0.1", "--port", "0", "--no-mdns"], {
    cwd, env,
    stdio: ["ignore", "pipe", "inherit"],
  });
  const stopped = once(bridge, "exit");
  const timeout = AbortSignal.timeout(5000);
  const startup = createInterface({ input: bridge.stdout });
  const line = await once(startup, "line", { signal: timeout }).then(([line]) => line);
  const port = /port (\d+)$/u.exec(line)?.[1];
  assert.ok(port, "bridge reported a listening port");

  const frames = [];
  socket = new WebSocket(`wss://127.0.0.1:${port}/device`, {
    minVersion: "TLSv1.2", maxVersion: "TLSv1.2", ciphers: "ECDHE-PSK-CHACHA20-POLY1305",
    rejectUnauthorized: false, pskCallback: () => ({ identity: device, psk: Buffer.from(token, "hex") }),
  });
  socket.on("open", () => socket.send(JSON.stringify({ t: "hello", v: 1, device_id: device, gen: 1, tv: 2 })));
  await new Promise((resolve, reject) => {
    timeout.addEventListener("abort", () => reject(new Error("Smoke test timed out")), { once: true });
    socket.on("error", reject);
    socket.on("message", (data) => {
      const frame = JSON.parse(data.toString());
      frames.push(frame);
      const hasTask = frames.some(({ task, tasks }) => task?.id === "t_demo" || tasks?.some(({ id }) => id === "t_demo"));
      if (hasTask && frames.some(({ t }) => t === "settings")) resolve();
    });
  });
  assert.deepEqual(frames.slice(0, 3).map(({ t }) => t), ["hello", "state", "settings"]);
  assert.equal(frames[0].utc_offset, -new Date().getTimezoneOffset() || 0);
  assert.equal(frames[2].values.volume, 60);
  const reload = new Promise((resolve, reject) => {
    const timer = setTimeout(() => reject(new Error("Config reload timed out")), 5000);
    const receive = (data) => {
      const frame = JSON.parse(data.toString());
      if (frame.t !== "settings" || frame.values.quiet_start !== 1320) return;
      clearTimeout(timer);
      socket.off("message", receive);
      resolve();
    };
    socket.on("message", receive);
  });
  await Promise.all([reload, pebble("config", "set", "device.quiet_start", "22:00")]);
  socket.send(JSON.stringify({ t: "crash", reason: "panic", fw: "0.1.1", pc: "0x42001234", at: 1764400000 }));
  const pong = once(socket, "pong", { signal: timeout });
  socket.ping();
  await pong;
  const reports = JSON.parse((await pebble("crashes")).stdout);
  assert.deepEqual(reports, [{ t: "crash", device, reason: "panic", fw: "0.1.1", pc: "0x42001234", at: 1764400000, bt: [] }]);
  socket.close();
  bridge.kill("SIGTERM");
  const [code] = await stopped;
  assert.equal(code, 0);
  process.stdout.write("Smoke passed. Received hello, state, replayed task and reloaded settings, and saved a crash report.\n");
} finally {
  socket?.terminate();
  if (bridge && bridge.exitCode === null && bridge.signalCode === null) {
    const stopped = once(bridge, "exit");
    bridge.kill("SIGTERM");
    await stopped;
  }
  await rm(temporary, { recursive: true, force: true });
}
