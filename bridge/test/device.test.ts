import { chmod, lstat, mkdir, mkdtemp, rm, symlink, writeFile } from "node:fs/promises";
import { join } from "node:path";
import { tmpdir } from "node:os";
import { once } from "node:events";
import { connect as netConnect } from "node:net";
import WebSocket from "ws";
import { AdmissionSlots } from "../src/device/transport.js";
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

it.each([
  ["wrong PSK", { pskCallback: () => ({ identity: DEVICE, psk: Buffer.alloc(32) }) }],
  ["wrong cipher", { ciphers: "PSK-AES128-CBC-SHA256" }],
  ["wrong TLS version", { minVersion: "TLSv1.3", maxVersion: "TLSv1.3" } as const],
])("rejects a TLS client with the %s before upgrading", async (_reason, options) => {
  const socket = deviceSocket(url, pairing, options);
  await expect(once(socket, "open")).rejects.toThrow();
  expect(server.devices()[0]?.connected).toBe(false);
});

it.each([{ device_id: "b".repeat(32) }, { gen: 2 }, { tv: 1 }])(
  "rejects a hello that does not match the TLS principal (%j)", async (mismatch) => {
    const socket = deviceSocket(url, pairing);
    const frames: unknown[] = [];
    socket.on("message", (data) => frames.push(JSON.parse(data.toString())));
    await once(socket, "open");
    socket.send(JSON.stringify({ ...deviceHello(pairing), ...mismatch }));
    await once(socket, "close");
    expect(frames).toMatchObject([{ t: "hello", bridge_id: registry.snapshot().bridge_id }]);
    expect(server.devices()[0]?.connected).toBe(false);
  },
);

it("replaces the previous session and rejects its key after an atomic rotation", async () => {
  const first = deviceSocket(url, pairing);
  await once(first, "open");
  first.send(JSON.stringify(deviceHello(pairing)));
  await vi.waitFor(() => expect(server.devices()[0]?.connected).toBe(true));
  const replaced = once(first, "close");
  const second = deviceSocket(url, pairing);
  await once(second, "open");
  second.send(JSON.stringify(deviceHello(pairing)));
  await replaced;
  await vi.waitFor(() => expect(server.devices()[0]?.connected).toBe(true));

  const rotated = { ...pairing, k_link: hex(32), generation: 2 };
  new DeviceRegistry(dir).update(({ devices }) => devices.set(DEVICE, rotated));
  await expect(once(deviceSocket(url, pairing), "open")).rejects.toThrow();
  const closed = once(second, "close");
  server.registryChanged();
  await closed;
  const valid = deviceSocket(url, rotated);
  await once(valid, "open");
  valid.terminate();
});

it("enforces the per-IP limit while TLS handshakes or upgrades are still pending", async () => {
  const port = Number(new URL(url).port);
  const stalled = Array.from({ length: 4 }, () => netConnect(port, "127.0.0.1"));
  try {
    await Promise.all(stalled.map((socket) => once(socket, "connect")));
    await expect(once(deviceSocket(url, pairing), "open")).rejects.toThrow();
    stalled[0]!.destroy();
    await vi.waitFor(async () => {
      const valid = deviceSocket(url, pairing);
      try { await once(valid, "open"); } finally { valid.terminate(); }
    });
  } finally {
    stalled.forEach((socket) => socket.destroy());
  }
});

it("bounds concurrent admissions across source addresses and releases completed slots", () => {
  const slots = new AdmissionSlots();
  const releases = Array.from({ length: 16 }, (_, index) => slots.acquire(`192.0.2.${index + 1}`));
  expect(releases.every(Boolean)).toBe(true);
  expect(slots.acquire("192.0.2.17")).toBeUndefined();
  releases[0]!();
  expect(slots.acquire("192.0.2.17")).toBeTypeOf("function");
});

it("requires an explicit legacy allowlist, while serving TLS on the same port", async () => {
  const legacyId = "pebble-a1b2";
  const otherId = "pebble-c3d4";
  const token = hex(32);
  const otherToken = hex(32);
  registry.update(({ devices }) => {
    for (const [id, bearer] of [[legacyId, token], [otherId, otherToken]] as const) {
      devices.set(id, { legacy: true, device_id: id, label: id, board: "round-demo", grants: [], token: bearer });
    }
  });
  const plaintext = (base: string, token: string) =>
    new WebSocket(base.replace("wss:", "ws:"), { headers: { authorization: `Bearer ${token}` } });
  await expect(once(plaintext(url, token), "open")).rejects.toThrow();
  const migration = new DeviceServer(registry, state, undefined, { legacy: new Set([legacyId]) });
  try {
    const port = await migration.start({ host: "127.0.0.1", port: 0, advertise: false });
    const base = `wss://127.0.0.1:${port}/device`;
    await expect(once(plaintext(base, otherToken), "open")).rejects.toThrow(/401/u);
    const legacy = plaintext(base, token);
    const frames: unknown[] = [];
    legacy.on("message", (data) => frames.push(JSON.parse(data.toString())));
    await once(legacy, "open");
    legacy.send(JSON.stringify({ t: "hello", v: 1, device: legacyId }));
    await vi.waitFor(() => expect(frames).toHaveLength(2));
    expect(frames[0]).not.toHaveProperty("bridge_id");
    expect(frames[0]).not.toHaveProperty("voice");
    expect(migration.devices().find(({ id }) => id === legacyId)?.grants).toEqual([]);
    const valid = deviceSocket(base, pairing);
    await once(valid, "open");
    valid.terminate();
    legacy.terminate();
  } finally {
    await migration.close();
  }
});

it("binds approval tokens to their device sessions and claims a request across devices", async () => {
  const other = { ...pairing, device_id: hex(16), k_link: hex(32), k_admin: hex(32), grants: ["display", "respond"] as const };
  registry.setGrant(pairing.device_id, "respond", true);
  registry.update(({ devices }) => devices.set(other.device_id, { ...other, grants: [...other.grants] }));
  const dispatch = vi.fn(async () => undefined);
  const bridge = new DeviceServer(registry, state, undefined, { respond: dispatch, notifyAction: () => {} });
  const task = state.current.tasks[0]!;
  state.apply("demo", { kind: "patch", tasks: [{ updated: 2, task: { ...task, request: {
    id: "r_example", kind: "approval", summary: "Run: npm test", detail: "npm test", blocking: true,
    context: "c_example", options: [{ id: "accept", label: "Approve" }],
  } } }] });
  try {
    const port = await bridge.start({ host: "127.0.0.1", port: 0, advertise: false });
    const address = `wss://127.0.0.1:${port}/device`;
    const connect = async (device: EnrolledDevice) => {
      const socket = deviceSocket(address, device);
      const frames: Record<string, unknown>[] = [];
      socket.on("message", (data) => frames.push(record(JSON.parse(data.toString()))));
      await once(socket, "open");
      socket.send(JSON.stringify(deviceHello(device)));
      await vi.waitFor(() => expect(frames[1]?.t).toBe("state"));
      const [visible] = frames[1]!.tasks as Array<{ request: { offer: string } }>;
      const reply = (offer: string) => socket.send(JSON.stringify({
        t: "respond", task: task.id, request: "r_example", option: "accept", offer,
      }));
      return { frames, reply, offer: visible!.request.offer };
    };
    const first = await connect(pairing);
    const second = await connect({ ...other, grants: [...other.grants] });
    expect(first.offer).not.toBe(second.offer);
    second.reply(first.offer);
    await vi.waitFor(() => expect(second.frames[2]).toMatchObject({ t: "respond.result", ok: false }));
    first.reply(first.offer);
    second.reply(second.offer);
    await vi.waitFor(() => {
      expect(first.frames.length).toBeGreaterThanOrEqual(3);
      expect(second.frames.length).toBeGreaterThanOrEqual(4);
    });
    expect([first.frames[2], second.frames[3]].filter((frame) => frame?.ok === true)).toHaveLength(1);
    expect(dispatch).toHaveBeenCalledOnce();
  } finally {
    await bridge.close();
  }
});
