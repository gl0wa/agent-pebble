import { once } from "node:events";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { createServer, type IncomingMessage, type ServerResponse } from "node:http";
import { createServer as createLocalServer } from "node:net";
import { join } from "node:path";
import { expect, it, vi } from "vitest";
import vectors from "../../protocol/vectors/http-v2.json" with { type: "json" };
import { deviceManagement, ota } from "../src/cli/ota.js";
import { managementTarget } from "../src/cli/management-target.js";
import { challengeMac, manage, responseMac, sha256, signRequest } from "../src/device/http-management.js";
import { DeviceRegistry } from "../src/device/registry.js";
import { enrollFixture } from "./fixtures/device.js";

const discovery = vi.hoisted(() => ({ find: vi.fn(), destroy: vi.fn() }));
vi.mock("bonjour-service", () => ({ default: class {
  find = discovery.find;
  destroy = discovery.destroy;
} }));

it("matches every shared HTTP MAC vector", () => {
  expect(sha256(vectors.challenge_input)).toHaveLength(64);
  expect(challengeMac(vectors, vectors.client_nonce, vectors.challenge)).toBe(vectors.challenge_mac);
  for (const sample of vectors.cases) {
    const route = sample.target as "/info" | "/ota";
    const flags = sample.flags as "-" | "allow-downgrade";
    const request = signRequest(vectors, vectors.challenge, route, Buffer.from(sample.body_hex, "hex"), flags);
    expect(request).toEqual({ requestHash: sample.request_sha256, headers: {
      authorization: sample.authorization,
      "x-content-sha256": sample.body_sha256,
      "x-pebble-flags": flags,
      "content-length": sample.length,
    } });
    expect(responseMac(vectors, request.requestHash, sample.status, Buffer.from(sample.response_body_hex, "hex")))
      .toBe(sample.response_mac);
  }
});

function send(response: ServerResponse, body: Buffer, status = 200, mac?: string | string[]) {
  response.setHeader("content-length", body.length);
  if (mac) response.setHeader("x-pebble-mac", mac);
  response.writeHead(status).end(body);
}

async function bytes(request: IncomingMessage): Promise<Buffer> {
  const chunks: Buffer[] = [];
  for await (const chunk of request) chunks.push(chunk);
  return Buffer.concat(chunks);
}

async function serving(handler: (input: IncomingMessage, reply: ServerResponse) => Promise<void>) {
  const server = createServer((input, reply) => handler(input, reply).catch((error: unknown) => {
    reply.destroy(error instanceof Error ? error : undefined);
  }));
  server.listen(0, "127.0.0.1");
  await once(server, "listening");
  const port = (server.address() as { port: number }).port;
  return { port, url: new URL(`http://127.0.0.1:${port}`), close: () => new Promise<void>((resolve) => server.close(() => resolve())) };
}

it("uses mDNS for OTA by device ID and authenticates info, reboot and the exact OTA artifact", async () => {
  const dir = await mkdtemp("/tmp/pebble-http-");
  const registry = new DeviceRegistry(dir);
  const pair = { ...enrollFixture(registry), bridge_id: registry.snapshot().bridge_id };
  const image = Buffer.alloc(128 * 1024 + 3, 0x5a);
  const seen: string[] = [];
  const nonces = new Set<string>();
  let challenge: string | undefined;
  const service = await serving(async (input, reply) => {
    const route = input.url as "/ota" | "/info" | "/reboot" | "/challenge";
    seen.push(`${input.method} ${route}`);
    const body = await bytes(input);
    if (route === "/challenge") {
      const { nonce } = JSON.parse(body.toString());
      expect(nonce).toMatch(/^[a-f0-9]{32}$/u);
      nonces.add(nonce);
      challenge = nonces.size.toString(16).padStart(32, "0");
      send(reply, Buffer.from(JSON.stringify({ challenge, mac: challengeMac(pair, nonce, challenge) })));
      return;
    }
    expect(challenge).toBeDefined();
    const signed = signRequest(pair, challenge!, route, body, route === "/ota" ? "allow-downgrade" : "-");
    challenge = undefined;
    for (const [name, value] of Object.entries(signed.headers)) expect(input.headers[name]).toBe(String(value));
    expect(body).toEqual(route === "/ota" ? image : Buffer.alloc(0));
    const response = Buffer.from(JSON.stringify(route === "/info" ? { device_id: pair.device_id } : { ok: true }));
    send(reply, response, 200, responseMac(pair, signed.requestHash, 200, response));
  });
  discovery.find.mockImplementation((_query, callback) => {
    callback({ name: pair.label, port: service.port, addresses: ["127.0.0.1"], txt: { device_id: pair.device_id } });
  });
  try {
    const target = { target: pair.device_id, registry, dir };
    const bin = join(dir, "sample.bin");
    await writeFile(bin, image);
    const progress = vi.fn();
    await ota({ ...target, bin, progress, allowDowngrade: true });
    await expect(deviceManagement(target, "/info")).resolves.toEqual({ device_id: pair.device_id });
    await expect(deviceManagement(target, "/reboot")).resolves.toEqual({ ok: true });
    expect(progress).toHaveBeenLastCalledWith(image.length, image.length);
    expect(seen).toEqual(["POST /challenge", "POST /ota", "POST /challenge", "POST /info", "POST /challenge", "POST /reboot"]);
    expect(nonces.size).toBe(3);
  } finally {
    discovery.find.mockReset();
    await service.close();
    await rm(dir, { recursive: true, force: true });
  }
});

it("uses the connected device address before discovery", async () => {
  const dir = await mkdtemp("/tmp/pebble-http-");
  const registry = new DeviceRegistry(dir);
  const pair = enrollFixture(registry);
  const control = createLocalServer((socket) => socket.once("data", () => socket.end(JSON.stringify({
    value: [{ id: pair.device_id, host: "192.0.2.12", connected: true }],
  }) + "\n")));
  control.listen(join(dir, "bridge.sock"));
  try {
    await once(control, "listening");
    discovery.find.mockClear();
    const selected = await managementTarget({ target: pair.device_id, registry, dir });
    expect(selected.base.href).toBe("http://192.0.2.12/");
    expect(discovery.find).not.toHaveBeenCalled();
  } finally {
    await new Promise<void>((resolve) => control.close(() => resolve()));
    await rm(dir, { recursive: true, force: true });
  }
});

it.each([
  ["bad challenge", "Could not authenticate the device challenge"],
  ["altered body", "Could not authenticate the device response"],
  ["altered status", "Could not authenticate the device response"],
  ["duplicate MAC", "Invalid device HTTP response headers"],
  ["signed error", "rejected (HTTP 409)"],
])("rejects %s", async (behavior, message) => {
  const challenge = vectors.challenge;
  let dispatched = 0;
  const service = await serving(async (input, reply) => {
    const body = await bytes(input);
    if (input.url === "/challenge") {
      const { nonce } = JSON.parse(body.toString());
      const mac = behavior === "bad challenge" ? vectors.challenge_mac : challengeMac(vectors, nonce, challenge);
      send(reply, Buffer.from(JSON.stringify({ challenge, mac })));
      return;
    }
    dispatched++;
    const signed = signRequest(vectors, challenge, "/reboot", body, "-");
    const response = Buffer.from('{"ok":true}');
    const status = behavior === "signed error" ? 409 : 200;
    const mac = responseMac(vectors, signed.requestHash, status, response);
    send(reply, behavior === "altered body" ? Buffer.from('{"ok":false}') : response,
      behavior === "altered status" ? 202 : status, behavior === "duplicate MAC" ? [mac, mac] : mac);
  });
  try {
    await expect(manage(service.url, vectors, "/reboot")).rejects.toThrow(message);
    expect(dispatched).toBe(behavior === "bad challenge" ? 0 : 1);
  } finally {
    await service.close();
  }
});
