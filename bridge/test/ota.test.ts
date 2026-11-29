import { once } from "node:events";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { createServer } from "node:http";
import { join } from "node:path";
import { expect, it } from "vitest";
import { ota } from "../src/cli/ota.js";
import { DeviceRegistry } from "../src/device/registry.js";

it("verifies the paired device and streams the raw OTA body with progress", async () => {
  const dir = await mkdtemp("/tmp/pebble-ota-");
  const registry = new DeviceRegistry(dir);
  const token = registry.newToken();
  const pendingToken = registry.newToken();
  const image = Buffer.from([0xe9, 0x02, 0x01, 0x00, 0xff]);
  const device = "pebble-a1b2";
  const calls: string[] = [];
  let received: Buffer | undefined;
  const server = createServer(async (request, response) => {
    calls.push(`${request.method} ${request.url}`);
    if (request.headers.authorization !== `Bearer ${token}`) {
      response.writeHead(401).end();
    } else if (request.url === "/info") {
      response.end(JSON.stringify({ device }));
    } else if (request.url === "/ota") {
      const chunks: Buffer[] = [];
      for await (const chunk of request) chunks.push(chunk);
      received = Buffer.concat(chunks);
      const valid = request.headers["content-length"] === String(image.length) &&
        request.headers["content-type"] === "application/octet-stream";
      response.writeHead(valid ? 200 : 400).end(JSON.stringify({ ok: valid }));
    } else {
      response.writeHead(404).end();
    }
  });
  try {
    const bin = join(dir, "test.bin");
    await writeFile(bin, image);
    await registry.provisioning(async (devices, save) => {
      devices.set(device, { token, pendingToken });
      save();
    });
    const progress: [number, number][] = [];
    server.listen(0, "127.0.0.1");
    await once(server, "listening");
    const bound = server.address();
    if (!bound || typeof bound === "string") throw new Error("missing test port");
    await ota({ target: `127.0.0.1:${bound.port}`, bin, dir, registry,
      progress: (sent, total) => progress.push([sent, total]) });
    expect(calls).toEqual(["GET /info", "GET /info", "POST /ota"]);
    expect(received).toEqual(image);
    expect(progress.at(-1)).toEqual([image.length, image.length]);
  } finally {
    if (server.listening) await new Promise<void>((resolve) => server.close(() => resolve()));
    await rm(dir, { recursive: true, force: true });
  }
});
