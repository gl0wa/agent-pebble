import { EventEmitter } from "node:events";
import { mkdtemp, rm } from "node:fs/promises";
import { afterEach, beforeEach, expect, it, vi } from "vitest";
import { enroll } from "../src/cli/enroll.js";
import { provision, wifiProfile } from "../src/cli/provision.js";
import { DeviceRegistry, hex } from "../src/device/registry.js";

const usb = vi.hoisted(() => ({ write: vi.fn<(line: string) => string | undefined>(), close: vi.fn() }));
vi.mock("../src/cli/serial.js", () => ({
  openConsolePort: async () => ({
    serial: new class extends EventEmitter {
      write(line: string, callback: () => void) {
        const response = usb.write(line);
        callback();
        if (response !== undefined) {
          this.emit("data", Buffer.from("I (0) demo: console ready\n"));
          this.emit("data", Buffer.from(response.slice(0, 8)));
          this.emit("data", Buffer.from(response.slice(8)));
        }
      }
    }(),
    close: async () => { usb.close(); },
  }),
}));

const label = "pebble-a1b2";
const opts = { port: "fake-tty", ssid: "Example Wi-Fi" };
const board = "round-demo";
const legacyToken = hex(32);
let dir: string;
let registry: DeviceRegistry;

beforeEach(async () => {
  dir = await mkdtemp("/tmp/pebble-enroll-");
  registry = new DeviceRegistry(dir);
  registry.update(({ devices }) => devices.set(label, {
    legacy: true, label, device_id: label, board, grants: [], token: legacyToken,
  }));
  usb.write.mockReset();
  usb.close.mockClear();
  vi.stubEnv("PEBBLE_WIFI_PASS", "example-pass");
});

afterEach(async () => {
  vi.useRealTimers();
  vi.unstubAllEnvs();
  await rm(dir, { recursive: true, force: true });
});

const ok = (value: object) => `PEBBLE_OK ${JSON.stringify(value)}\n`;
const initialInfo = { device: label, board, bridge: "auto" };

it.each([false, true])("replays the exact pending record after a lost acknowledgement (v2 ID reported: %s)", async (v2Info) => {
  vi.useFakeTimers();
  let written: string | undefined;
  let pair: { device_id: string; gen: number } | undefined;
  usb.write.mockImplementation((line) => {
    if (line === "pebble.info\n") {
      return ok(pair && v2Info ? { ...initialInfo, device_id: pair.device_id, gen: pair.gen } : initialInfo);
    }
    expect(line.startsWith("pebble.enroll ")).toBe(true);
    if (!written) {
      written = line;
      const payload = JSON.parse(line.slice("pebble.enroll ".length));
      pair = { device_id: payload.device_id, gen: payload.gen };
      expect(payload).toMatchObject({
        v: 2, bridge: "auto", gen: 1, bridge_id: registry.snapshot().bridge_id,
        device_id: expect.stringMatching(/^[a-f0-9]{32}$/u),
        wifi_ssid: opts.ssid, wifi_pass: "example-pass",
      });
      expect(payload.k_link).not.toBe(payload.k_admin);
      expect(registry.read().has(payload.device_id)).toBe(false);
      expect(registry.read().get(label)).toMatchObject({ legacy: true });
      expect(registry.snapshot().pending.get(payload.device_id)).toMatchObject({
        generation: 1, k_link: payload.k_link, k_admin: payload.k_admin,
      });
      return;
    }
    expect(line).toBe(written);
    return ok(pair!);
  });
  const first = expect(enroll(registry, opts)).rejects.toThrow("did not reply");
  await vi.advanceTimersByTimeAsync(2200);
  await first;
  expect(registry.snapshot().pending.size).toBe(1);
  await expect(enroll(new DeviceRegistry(dir), opts)).resolves.toBe(pair!.device_id);
  expect(registry.snapshot().pending.size).toBe(0);
  expect(registry.read().has(label)).toBe(false);
  expect(registry.read().get(pair!.device_id)).toMatchObject({ generation: 1, grants: ["display"], board, label });
  expect(usb.close).toHaveBeenCalledTimes(2);
});

it("keeps the active pairing when an acknowledgement has an unexpected device or generation", async () => {
  const id = hex(16);
  registry.update(({ devices }) => devices.set(id, {
    device_id: id, label, board, generation: 2, grants: ["display", "respond"], k_link: hex(32), k_admin: hex(32),
  }));
  const previous = registry.read().get(id);
  usb.write.mockImplementation((line) => line === "pebble.info\n"
    ? ok({ ...initialInfo, device_id: id, gen: 2 }) : ok({ device_id: id, gen: 2 }));
  await expect(enroll(registry, opts)).rejects.toThrow("did not match");
  expect(registry.read().get(id)).toEqual(previous);
  expect(registry.snapshot().pending.get(id)?.generation).toBe(3);
});

it("rejects a changed retry payload before sending it to the device", async () => {
  usb.write.mockImplementation((line) => line === "pebble.info\n" ? ok(initialInfo) : ok({}));
  await expect(enroll(registry, opts)).rejects.toThrow("did not match");
  await expect(enroll(registry, { ...opts, bridge: "other.example:8787" })).rejects.toThrow("same bridge address");
  expect(usb.write).toHaveBeenCalledTimes(3);
});

it("provisions only Wi-Fi and leaves enrollment untouched", async () => {
  usb.write.mockImplementation((line) => line === "pebble.info\n" ? ok(initialInfo) : ok({}));
  const before = registry.read();
  await expect(provision(opts)).resolves.toBe(label);
  expect(usb.write.mock.calls).toEqual([
    ["pebble.info\n"],
    [`pebble.provision ${JSON.stringify({ wifi_ssid: opts.ssid, wifi_pass: "example-pass" })}\n`],
  ]);
  expect(registry.read()).toEqual(before);
});

it.each(["add", "remove"] as const)("sends a dedicated Wi-Fi %s command without rotating keys", async (action) => {
  usb.write.mockReturnValueOnce(ok(initialInfo)).mockReturnValueOnce(ok({}));
  await wifiProfile(action, opts);
  expect(usb.write.mock.calls).toEqual([["pebble.info\n"], [`pebble.wifi ${JSON.stringify({
    action, wifi_ssid: opts.ssid, ...(action === "add" ? { wifi_pass: "example-pass" } : {}),
  })}\n`]]);
  expect(usb.close).toHaveBeenCalledOnce();
});

it("rejects invalid Wi-Fi profiles before opening USB", async () => {
  vi.stubEnv("PEBBLE_WIFI_PASS", undefined);
  await expect(wifiProfile("add", opts)).rejects.toThrow(/wifi-pass-file/);
  await expect(wifiProfile("remove", { ...opts, ssid: "é".repeat(17) })).rejects.toThrow(/SSID/);
  await expect(wifiProfile("remove", { ...opts, wifiPassFile: "unused" })).rejects.toThrow(/Remove/);
  expect(usb.write).not.toHaveBeenCalled();
});

it("changes the bridge route without sending ambient Wi-Fi credentials", async () => {
  usb.write.mockReturnValueOnce(ok(initialInfo)).mockReturnValueOnce(ok({}));
  const bridge = "auto+bridge.example:443";
  await provision({ port: opts.port, bridge });
  expect(usb.write.mock.calls[1]).toEqual([`pebble.provision ${JSON.stringify({ bridge })}\n`]);
  await expect(provision({ port: opts.port, bridge: "auto+:443" })).rejects.toThrow(/host:port/);
});
