import { mkdir, mkdtemp, rm } from "node:fs/promises";
import { join } from "node:path";
import { tmpdir } from "node:os";
import { once } from "node:events";
import WebSocket from "ws";
import { afterEach, beforeEach, expect, it, vi } from "vitest";
import { DeviceRegistry } from "../src/device/registry.js";
import { DeviceServer } from "../src/device/server.js";
import { controlRequest, LocalControl } from "../src/device/control.js";
import { StateStore } from "../src/core/state.js";
import { record } from "../src/core/protocol.js";
import { configCommand } from "../src/cli/config.js";
import { saveConfig } from "../src/core/config.js";

const device = "pebble-a1b2";
let dir: string;
let token: string;
let url: string;
let registry: DeviceRegistry;
let server: DeviceServer;
let state: StateStore;

beforeEach(async () => {
  // Keep the full Unix socket path short on macOS.
  dir = await mkdtemp(join("/tmp", "pebble-"));
  registry = new DeviceRegistry(dir);
  token = registry.newToken();
  await registry.provisioning(async (devices, save) => {
    devices.set(device, { token, board: "round-demo" });
    save();
  });
  state = new StateStore();
  state.apply("demo", {
    kind: "snapshot",
    envs: [{ id: "demo", name: "Demo", kind: "t3", online: true }],
    tasks: [{
      updated: 1,
      task: { id: "t_demo", env: "demo", title: "Count bird visits", project: "Meadow", phase: "running",
        provider: "codex", model: "GPT 5" },
    }],
  });
  server = new DeviceServer(registry, state);
  url = `ws://127.0.0.1:${await server.start({ host: "127.0.0.1", port: 0, advertise: false })}/device`;
});

afterEach(async () => {
  await server.close();
  await rm(dir, { recursive: true, force: true });
});

it("rejects unknown bearer tokens with HTTP 401", async () => {
  const socket = new WebSocket(url, { headers: { authorization: `Bearer ${registry.newToken()}` } });
  const result = once(socket, "unexpected-response");
  const [, response] = await result;
  expect(response.statusCode).toBe(401);
  response.resume();
  socket.on("error", () => {});
  socket.terminate();
});

it.each([false, true])("migrates legacy device grants using the previous respond.enabled value (%s)", async (enabled) => {
  saveConfig(dir, { respond: { enabled } });
  await configCommand(dir, ["set", "respond.enabled", String(!enabled)], () => {});
  const grants = enabled ? ["display", "respond"] : ["display"];
  expect(registry.read().get(device)?.grants).toEqual(grants);
  expect(registry.hasGrant(device, `Bearer ${token}`, "voice")).toBe(false);
  expect(await registry.setGrant(device, "voice", true)).toEqual([...grants, "voice"]);
  expect(registry.hasGrant(device, `Bearer ${token}`, "voice")).toBe(true);
  expect(await registry.setGrant(device, "voice", false)).toEqual(grants);
  expect(registry.authenticate(`Bearer ${token}`)).toBe(device);
});

it("sends hello then the current state and tracks authenticated device focus and status", async () => {
  const frames: unknown[] = [];
  const socket = new WebSocket(url, { headers: { authorization: `Bearer ${token}` } });
  socket.on("message", (data) => frames.push(JSON.parse(data.toString())));
  await once(socket, "open");
  socket.send(JSON.stringify({ t: "hello", v: 1, device, board: "round-demo", fw: "0.1.0" }));
  socket.send(JSON.stringify({ t: "focus", task: "t_demo" }));
  socket.send(JSON.stringify({ t: "status", batt: 87, charging: true, rssi: -42 }));
  await vi.waitFor(() => {
    expect(frames).toMatchObject([{ t: "hello", v: 1, envs: [{ id: "demo" }] },
      { t: "state", tasks: [{ id: "t_demo", phase: "running" }] }]);
    expect(server.devices()).toMatchObject([{ id: device, connected: true, focus: "t_demo",
      status: { batt: 87, charging: true, rssi: -42 } }]);
  });
  socket.send(JSON.stringify({ t: "focus", task: null }));
  await vi.waitFor(() => expect(server.devices()[0]?.focus).toBeNull());
  socket.close();
  await once(socket, "close");
});

it("exposes state and filtered device logs over the private local control socket", async () => {
  const control = new LocalControl(dir, state, server);
  await control.start();
  try {
    const socket = new WebSocket(url, { headers: { authorization: `Bearer ${token}` } });
    await once(socket, "open");
    socket.send(JSON.stringify({ t: "hello", v: 1, device }));
    for await (const result of controlRequest(dir, { command: "state" })) {
      expect(record(result).t).toBe("state");
    }
    const controller = new AbortController();
    const logs = controlRequest(dir, { command: "logs", device }, controller.signal);
    const next = logs.next();
    await vi.waitFor(() => expect(server.logs.listenerCount("log")).toBe(1));
    socket.send(JSON.stringify({ t: "log", lvl: "I", tag: "wifi", msg: `example ${token}` }));
    expect(await next).toMatchObject({ value: { lvl: "I", tag: "wifi", msg: "example [redacted]" } });
    controller.abort();
    await logs.return(undefined);
    socket.close();
    await once(socket, "close");
  } finally {
    await control.close();
  }
});

it("does not remove an existing regular control socket path", async () => {
  const unrelated = await mkdtemp(join(tmpdir(), "pebble-path-"));
  try {
    await mkdir(join(unrelated, "bridge.sock"));
    const control = new LocalControl(unrelated, state, server);
    await expect(control.start()).rejects.toThrow(/already occupies/u);
  } finally {
    await rm(unrelated, { recursive: true, force: true });
  }
});

it("replays prior log entries using the same level and tag filters as live logs", async () => {
  const control = new LocalControl(dir, state, server);
  const controller = new AbortController();
  const socket = new WebSocket(url, { headers: { authorization: `Bearer ${token}` } });
  try {
    await control.start();
    await once(socket, "open");
    socket.send(JSON.stringify({ t: "hello", v: 1, device }));
    const log = (lvl: string, tag: string, msg: string) => socket.send(JSON.stringify({ t: "log", lvl, tag, msg }));
    log("I", "wifi", "Below the selected level");
    log("E", "other", "Different tag");
    log("W", "wifi", "Replayed line");
    await vi.waitFor(() => expect(server.replayLogs(device, 0)).toHaveLength(3));
    const stream = controlRequest(dir, { command: "logs", device, level: "W", tag: "wifi", since: 0 }, controller.signal);
    expect(await stream.next()).toMatchObject({ value: { lvl: "W", msg: "Replayed line" } });
    log("E", "wifi", "Live line");
    expect(await stream.next()).toMatchObject({ value: { lvl: "E", msg: "Live line" } });
    controller.abort();
    await stream.return(undefined);
  } finally {
    controller.abort();
    socket.terminate();
    await control.close();
  }
});
