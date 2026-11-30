import { once } from "node:events";
import { mkdtemp, readFile, rm, stat } from "node:fs/promises";
import { createServer } from "node:http";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { expect, it, vi } from "vitest";
import { WebSocketServer } from "ws";
import { importLinkedT3, linkedSetupScopes } from "../src/adapters/t3-linked.js";
import { envCommand } from "../src/cli/config.js";
import { readConfig, saveConfig } from "../src/core/config.js";

const origin = "https://workstation.example.test";
const invalidOrigin = "https://other.example.test";
const peer = { environmentId: "example-workstation", label: "Workstation", status: "reachable", access: "full-access" };
const describe = (environmentId: string) => ({ environmentId, orchestrationProtocolVersion: 2 });

it("requires explicit opt-in before looking up the local T3 server", async () => {
  const dir = await mkdtemp(join(tmpdir(), "pebble-linked-disabled-"));
  try {
    await expect(envCommand(dir, ["import-linked"], () => {})).rejects.toThrow("Enable adapters.t3Linked");
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
});

it("mints separate scoped credentials for matching HTTPS peers and leaves mismatched routes unpaired", async () => {
  const dir = await mkdtemp(join(tmpdir(), "pebble-linked-"));
  const setupScopes = linkedSetupScopes(true);
  const requests: string[] = [];
  const exchanges: unknown[] = [];
  const http = createServer((request, response) => {
    if (request.url === "/.well-known/t3/environment") {
      response.end(JSON.stringify(describe("example-mac")));
    } else if (request.headers.authorization !== "Bearer synthetic-setup") {
      response.writeHead(401).end();
    } else if (request.url === "/api/auth/session") {
      response.end(JSON.stringify({ authenticated: true, permissions: setupScopes }));
    } else if (request.url === "/api/auth/websocket-ticket") {
      response.end(JSON.stringify({ ticket: "synthetic-ticket" }));
    } else response.writeHead(404).end();
  });
  const ws = new WebSocketServer({ server: http });
  ws.on("connection", (socket) => {
    socket.on("message", (data) => {
      const frame = JSON.parse(data.toString());
      requests.push(frame.tag);
      const value = frame.tag === "peerLinks.list" ? {
        links: [
          { ...peer, urls: ["http://localhost", invalidOrigin, origin] },
          { ...peer, environmentId: "mismatch", urls: [invalidOrigin] },
          { ...peer, environmentId: "read-link", access: "read-only", urls: [origin] },
        ],
      } : {
        type: "credential", environmentId: frame.payload.environmentId,
        credential: `synthetic-code-${requests.length}`, urls: [origin],
      };
      socket.send(JSON.stringify({ _tag: "Exit", requestId: frame.id, exit: { _tag: "Success", value } }));
    });
  });
  http.listen(0, "127.0.0.1");
  await once(http, "listening");
  const address = http.address();
  if (!address || typeof address === "string") throw new Error("Missing mock server address");
  const fetch = globalThis.fetch;
  const mockedFetch = vi.fn(async (input: URL, init?: RequestInit) => {
    if (input.origin === invalidOrigin) {
      expect(input.pathname).toBe("/.well-known/t3/environment");
      expect(init?.headers).toBeUndefined();
      return Response.json(describe("different-machine"));
    }
    if (input.origin !== origin) return fetch(input, init);
    if (input.pathname === "/.well-known/t3/environment") return Response.json(describe(peer.environmentId));
    expect(input.pathname).toBe("/oauth/token");
    expect(init?.method).toBe("POST");
    expect(init?.redirect).toBe("error");
    expect(new Headers(init?.headers).has("dpop")).toBe(true);
    const form = init?.body as URLSearchParams;
    const scope = form.get("scope");
    exchanges.push([form.get("subject_token"), scope]);
    return Response.json({
      access_token: `synthetic-token-${exchanges.length}`,
      issued_token_type: "urn:ietf:params:oauth:token-type:access_token",
      token_type: "DPoP", expires_in: 3600, scope,
    });
  });
  vi.stubGlobal("fetch", mockedFetch);
  try {
    saveConfig(dir, { adapters: { t3Linked: true } });
    const result = await importLinkedT3(dir, new URL(`http://127.0.0.1:${address.port}`), "synthetic-setup", true);
    expect(result).toEqual({ imported: 1, skipped: 1, failed: 1, operateFailed: 0 });
    expect(requests).toEqual(["peerLinks.list", "peerLinks.pairClient", "peerLinks.pairClient"]);
    expect(exchanges).toEqual([
      ["synthetic-code-2", "orchestration:read"], ["synthetic-code-3", "orchestration:operate"],
    ]);
    const config = readConfig(dir);
    expect(config.environments).toHaveLength(2);
    const imported = config.environments[1]!;
    expect(imported).toMatchObject({ kind: "t3", url: origin, name: "Workstation" });
    for (const [suffix, scope] of [["-token", "read"], ["-operate-token", "operate"]]) {
      const path = join(dir, imported.id + suffix);
      expect((await stat(path)).mode & 0o777).toBe(0o600);
      expect(JSON.parse(await readFile(path, "utf8"))).toMatchObject({
        scope: `orchestration:${scope}`, origin, privateKey: expect.any(String),
      });
    }
    expect(await readFile(join(dir, "config.json"), "utf8")).not.toMatch(/synthetic-|PRIVATE KEY/u);
  } finally {
    vi.unstubAllGlobals();
    for (const socket of ws.clients) socket.terminate();
    await new Promise<void>((resolve) => ws.close(() => resolve()));
    await new Promise<void>((resolve) => http.close(() => resolve()));
    await rm(dir, { recursive: true, force: true });
  }
});
