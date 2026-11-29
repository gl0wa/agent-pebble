import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { randomBytes } from "node:crypto";
import { once } from "node:events";
import { mkdir, mkdtemp, rm, writeFile } from "node:fs/promises";
import { join } from "node:path";
import { createInterface } from "node:readline";
import { fileURLToPath } from "node:url";
import WebSocket from "ws";

const temporary = await mkdtemp("/tmp/pebble-smoke-");
const config = join(temporary, "agentpebble");
const token = randomBytes(32).toString("hex");
const device = "pebble-a1b2";
let bridge;
let socket;
try {
  await mkdir(config, { mode: 0o700 });
  await writeFile(join(config, "devices.json"), JSON.stringify({ [device]: { token } }), { mode: 0o600 });
  bridge = spawn("./bin/pebble", ["run", "--mock", "test/fixtures/demo.jsonl",
    "--listen", "127.0.0.1", "--port", "0", "--no-mdns"], {
    cwd: fileURLToPath(new URL("../", import.meta.url)),
    env: { ...process.env, XDG_CONFIG_HOME: temporary },
    stdio: ["ignore", "pipe", "inherit"],
  });
  const stopped = once(bridge, "exit");
  const timeout = AbortSignal.timeout(5000);
  const startup = createInterface({ input: bridge.stdout });
  const line = await once(startup, "line", { signal: timeout }).then(([line]) => line);
  const port = /port (\d+)$/u.exec(line)?.[1];
  assert.ok(port, "bridge reported a listening port");

  const frames = [];
  socket = new WebSocket(`ws://127.0.0.1:${port}/device`, { headers: { authorization: `Bearer ${token}` } });
  socket.on("open", () => socket.send(JSON.stringify({ t: "hello", v: 1, device })));
  await new Promise((resolve, reject) => {
    timeout.addEventListener("abort", () => reject(new Error("Smoke test timed out")), { once: true });
    socket.on("error", reject);
    socket.on("message", (data) => {
      const frame = JSON.parse(data.toString());
      frames.push(frame);
      if (frame.task?.id === "t_demo" || frame.tasks?.some(({ id }) => id === "t_demo")) resolve();
    });
  });
  assert.deepEqual(frames.slice(0, 2).map(({ t }) => t), ["hello", "state"]);
  socket.close();
  bridge.kill("SIGTERM");
  const [code] = await stopped;
  assert.equal(code, 0);
  process.stdout.write("Smoke passed. Received device hello, state and the replayed task.\n");
} finally {
  socket?.terminate();
  if (bridge && bridge.exitCode === null && bridge.signalCode === null) {
    const stopped = once(bridge, "exit");
    bridge.kill("SIGTERM");
    await stopped;
  }
  await rm(temporary, { recursive: true, force: true });
}
