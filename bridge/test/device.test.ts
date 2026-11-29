import { chmod, lstat, mkdir, mkdtemp, rm, symlink, writeFile } from "node:fs/promises";
import { join } from "node:path";
import { tmpdir } from "node:os";
import { once } from "node:events";
import { afterEach, beforeEach, expect, it, vi } from "vitest";
import { DeviceRegistry, type EnrolledDevice, hex } from "../src/device/registry.js";
import { DeviceServer } from "../src/device/server.js";
import { controlRequest, LocalControl } from "../src/device/control.js";
import { StateStore } from "../src/core/state.js";
import { record } from "../src/core/protocol.js";
import { DEVICE, deviceHello, deviceSocket, enrollFixture } from "./fixtures/device.js";

const device = DEVICE;
let dir: string;
let pairing: EnrolledDevice;
let url: string;
let registry: DeviceRegistry;
let server: DeviceServer;
let state: StateStore;

beforeEach(async () => {
  // Keep the full Unix socket path short on macOS.
  dir = await mkdtemp(join("/tmp", "pebble-"));
  registry = new DeviceRegistry(dir);
  pairing = enrollFixture(registry);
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
  url = `wss://127.0.0.1:${await server.start({ host: "127.0.0.1", port: 0, advertise: false })}/device`;
});

afterEach(async () => {
  await server.close();
  await rm(dir, { recursive: true, force: true });
});

it("migrates v1 registrations to private legacy records with no grants", async () => {
  const id = "pebble-a1b2";
  const token = hex(32);
  const path = join(dir, "devices.json");
  await writeFile(path, JSON.stringify({ [id]: { token, grants: ["display", "respond", "voice"] } }));
  expect(registry.ensureV2()).toMatchObject({ bridge_id: expect.stringMatching(/^[a-f0-9]{32}$/u) });
  expect(registry.read().get(id)).toMatchObject({ legacy: true, grants: [] });
  expect(() => registry.setGrant(id, "voice", true)).toThrow("Enroll the device over USB");
  expect((await lstat(path)).mode & 0o777).toBe(0o600);
});

it("rejects a registry with unsafe permissions or a symbolic link", async () => {
  const path = join(dir, "devices.json");
  await chmod(path, 0o640);
  expect(() => registry.snapshot()).toThrow("private 0600");
  await rm(path);
  await writeFile(join(dir, "other"), "{}", { mode: 0o600 });
  await symlink("other", path);
  expect(() => registry.snapshot()).toThrow("private 0600");
});

it("sends hello then the current state and tracks authenticated device focus and status", async () => {
  const frames: unknown[] = [];
  const socket = deviceSocket(url, pairing);
  socket.on("message", (data) => frames.push(JSON.parse(data.toString())));
  await once(socket, "open");
  socket.send(JSON.stringify({ ...deviceHello(pairing), board: "round-demo", fw: "0.1.0" }));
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
    const socket = deviceSocket(url, pairing);
    await once(socket, "open");
    socket.send(JSON.stringify(deviceHello(pairing)));
    for await (const result of controlRequest(dir, { command: "state" })) {
      expect(record(result).t).toBe("state");
    }
    const controller = new AbortController();
    const logs = controlRequest(dir, { command: "logs", device }, controller.signal);
    const next = logs.next();
    await vi.waitFor(() => expect(server.logs.listenerCount("log")).toBe(1));
    socket.send(JSON.stringify({ t: "log", lvl: "I", tag: "wifi", msg: `example ${pairing.k_link}` }));
    expect(await next).toMatchObject({ value: { lvl: "I", tag: "wifi", msg: "example [redacted-key]" } });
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
  const socket = deviceSocket(url, pairing);
  try {
    await control.start();
    await once(socket, "open");
    socket.send(JSON.stringify(deviceHello(pairing)));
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
