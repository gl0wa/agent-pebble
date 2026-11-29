import { createCipheriv, createHash, createPrivateKey, createPublicKey, diffieHellman } from "node:crypto";
import { EventEmitter } from "node:events";
import { mkdtempSync, rmSync, statSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { afterEach, beforeEach, describe, expect, it, vi } from "vitest";
import { provisionBle } from "../src/cli/provision-ble.js";
import { connectProvisioningGatt } from "../src/cli/provision-gatt.js";
import { DeviceRegistry } from "../src/device/registry.js";

const noble = vi.hoisted(() => ({ adapter: {} }));
vi.mock("@stoprocent/noble", () => ({
  default: new Proxy({}, {
    get(_target, property) {
      const value: unknown = Reflect.get(noble.adapter, property);
      return typeof value === "function" ? value.bind(noble.adapter) : value;
    },
  }),
}));

const hex = (value: string) => Buffer.from(value, "hex");
const DEVICE = "pebble-a1b2";
const PIN = "001234";
const OLD_TOKEN = "f".repeat(64);
const KEY_PREFIX = hex("302a300506032b656e032100");
const deviceKey = createPrivateKey({
  key: hex("302e020100300506032b656e042204205dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb"),
  type: "pkcs8", format: "der",
});
const devicePublic = createPublicKey(deviceKey).export({ type: "spki", format: "der" }).subarray(-32);
const iv = hex("000102030405060708090a0b0c0d0e0f");

function mockAdapter(peripherals: unknown[]) {
  const adapter = Object.assign(new EventEmitter(), {
    waitForPoweredOnAsync: vi.fn().mockResolvedValue(undefined),
    startScanningAsync: vi.fn(async () => {
      for (const peripheral of peripherals) adapter.emit("discover", peripheral);
    }),
    stopScanningAsync: vi.fn().mockResolvedValue(undefined),
    stop: vi.fn(),
  });
  noble.adapter = adapter;
  return adapter;
}

type DeviceBehavior = "connected" | "auth-error" | "lost-ack" | "rejected";

function mockPebble(registry: DeviceRegistry, behavior: DeviceBehavior) {
  let clientPublic: Buffer;
  let cipher: ReturnType<typeof createCipheriv>;
  let step = 0;
  let token = "";
  const requests: string[] = [];
  const config = [
    ["080262150a05436166c3a9120c6578616d706c652d70617373", "08036a00"],
    ["08047200", "08057a00"],
    ["5200", behavior === "auth-error" ? "08015a0410035000" : "08015a021001"],
    ["5200", "08015a165a140a093139322e302e322e341a05436166c3a92801"],
  ] as const;

  function respond(name: string, data: Buffer): Buffer {
    requests.push(name);
    switch (name) {
      case "proto-ver":
        expect(data.toString()).toBe("---");
        return Buffer.from(JSON.stringify({ pebble: { ver: "1", cap: ["pebble-token"] }, prov: { sec_ver: 1 } }));
      case "prov-session": {
        if (!cipher) {
          expect(data.subarray(0, 9)).toEqual(hex("10015a25a201220a20"));
          clientPublic = data.subarray(9);
          const publicKey = createPublicKey({ key: Buffer.concat([KEY_PREFIX, clientPublic]), type: "spki", format: "der" });
          const shared = diffieHellman({ privateKey: deviceKey, publicKey });
          const proof = createHash("sha256").update(PIN).digest();
          const key = Buffer.from(shared.map((byte, i) => byte ^ proof[i]!));
          cipher = createCipheriv("aes-256-ctr", key, iv);
          return Buffer.concat([hex("10015a390801aa01341220"), devicePublic, hex("1a10"), iv]);
        }
        expect(data.subarray(0, 11)).toEqual(hex("10015a270802b201221220"));
        expect(cipher.update(data.subarray(11))).toEqual(devicePublic);
        return Buffer.concat([hex("10015a270803ba01221a20"), cipher.update(clientPublic)]);
      }
      case "pebble-token": {
        const payload = JSON.parse(cipher.update(data).toString());
        token = payload.token;
        expect(payload).toEqual({ token: expect.stringMatching(/^[0-9a-f]{64}$/u), bridge: "auto" });
        expect(token).not.toBe(OLD_TOKEN);
        expect(registry.read().get(DEVICE)).toMatchObject({ token: OLD_TOKEN, pendingToken: token });
        if (behavior === "lost-ack") throw new Error("link lost");
        const reply = behavior === "rejected" ? { ok: false } : { ok: true, device: DEVICE };
        return cipher.update(Buffer.from(JSON.stringify(reply)));
      }
      case "prov-config": {
        expect(registry.read().get(DEVICE)).toMatchObject({ token, pendingToken: undefined });
        const [command, reply] = config[step++]!;
        expect(cipher.update(data)).toEqual(hex(command));
        return cipher.update(hex(reply));
      }
      default: throw Error("Unexpected GATT endpoint");
    }
  }

  const characteristics = ["prov-config", "proto-ver", "pebble-token", "prov-session"].map((name) => {
    let reply: Buffer;
    return {
      properties: ["read", "write"],
      discoverDescriptorsAsync: async () => [{ uuid: "2901", readValueAsync: async () => Buffer.from(name) }],
      writeAsync: async (data: Buffer, withoutResponse: boolean) => {
        expect(withoutResponse).toBe(false);
        reply = respond(name, data);
      },
      readAsync: async () => reply,
    };
  });
  const peripheral = {
    id: "mock-peripheral",
    advertisement: { localName: `PROV_${DEVICE}`, serviceUuids: [] },
    state: "disconnected",
    connectAsync: vi.fn(async () => { peripheral.state = "connected"; }),
    disconnectAsync: vi.fn(async () => { peripheral.state = "disconnected"; }),
    discoverServicesAsync: async () => [{
      uuid: "1775244d-6b43-439b-877c-060f2d9bed07",
      discoverCharacteristicsAsync: async () => characteristics,
    }],
  };
  const adapter = mockAdapter([peripheral]);
  return { adapter, peripheral, requests, token: () => token };
}

describe("BLE provisioning", () => {
  let dir: string;
  let registry: DeviceRegistry;
  let options: Parameters<typeof provisionBle>[1];

  beforeEach(async () => {
    dir = mkdtempSync(join(tmpdir(), "pebble-ble-"));
    registry = new DeviceRegistry(dir);
    await registry.provisioning(async (devices, save) => {
      devices.set(DEVICE, { token: OLD_TOKEN, board: "test-board", host: "192.0.2.2" });
      save();
    });
    options = { ssid: "Café", device: DEVICE, pinFile: join(dir, "pin"), wifiPassFile: join(dir, "password") };
    writeFileSync(options.pinFile!, `${PIN}\n`, { mode: 0o600 });
    writeFileSync(options.wifiPassFile!, "example-pass\r\n", { mode: 0o600 });
    vi.stubEnv("PEBBLE_WIFI_PASS", "ignored-by-file");
  });

  afterEach(() => {
    vi.useRealTimers();
    vi.unstubAllEnvs();
    rmSync(dir, { recursive: true, force: true });
  });

  it("discovers GATT endpoints, pairs, applies Wi-Fi, and polls until connected", async () => {
    const mock = mockPebble(registry, "connected");
    await expect(provisionBle(registry, options)).resolves.toBe(DEVICE);
    expect(mock.requests).toEqual([
      "proto-ver", "prov-session", "prov-session", "pebble-token",
      "prov-config", "prov-config", "prov-config", "prov-config",
    ]);
    expect(mock.adapter.stopScanningAsync).toHaveBeenCalledOnce();
    expect(mock.peripheral.disconnectAsync).toHaveBeenCalledOnce();
    expect(mock.adapter.stop).toHaveBeenCalledOnce();
    expect(registry.read().get(DEVICE)).toMatchObject({ token: mock.token(), board: "test-board", host: "192.0.2.4" });
    expect(statSync(join(dir, "devices.json")).mode & 0o777).toBe(0o600);
  });

  it("keeps the acknowledged token when Wi-Fi authentication fails", async () => {
    const mock = mockPebble(registry, "auth-error");
    vi.stubEnv("PEBBLE_WIFI_PASS", "example-pass");
    await expect(provisionBle(registry, { ...options, wifiPassFile: undefined })).rejects.toThrow("authenticate to Wi-Fi");
    expect(registry.read().get(DEVICE)).toMatchObject({ token: mock.token(), pendingToken: undefined });
    expect(mock.peripheral.disconnectAsync).toHaveBeenCalledOnce();
  });

  it("retains both tokens on a lost acknowledgement and reuses the pending token on retry", async () => {
    const first = mockPebble(registry, "lost-ack");
    await expect(provisionBle(registry, options)).rejects.toThrow("exchanging pebble-token data");
    expect(registry.authenticate(`Bearer ${OLD_TOKEN}`)).toBe(DEVICE);
    expect(registry.authenticate(`Bearer ${first.token()}`)).toBe(DEVICE);

    const retry = mockPebble(registry, "auth-error");
    await expect(provisionBle(registry, options)).rejects.toThrow("authenticate to Wi-Fi");
    expect(retry.token()).toBe(first.token());
    expect(registry.read().get(DEVICE)).toMatchObject({ token: first.token(), pendingToken: undefined });
  });

  it("restores the registry after an explicit token rejection", async () => {
    const mock = mockPebble(registry, "rejected");
    await expect(provisionBle(registry, options)).rejects.toThrow("rejected its bridge settings");
    expect(mock.requests).not.toContain("prov-config");
    expect(registry.read().get(DEVICE)).toMatchObject({ token: OLD_TOKEN, pendingToken: undefined });
  });

  it("does not pick a device automatically when several Pebbles advertise", async () => {
    vi.useFakeTimers();
    const adapter = mockAdapter(["pebble-a1b2", "pebble-c3d4", "another-ble-device"].map((id) => ({
      id, advertisement: { localName: `PROV_${id}` },
    })));
    const rejected = expect(connectProvisioningGatt()).rejects.toThrow("Several Pebbles are advertising");
    await vi.advanceTimersByTimeAsync(5000);
    await rejected;
    expect(adapter.stopScanningAsync).toHaveBeenCalledOnce();
    expect(adapter.stop).toHaveBeenCalledOnce();
  });
});
