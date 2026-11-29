import { once } from "node:events";
import { chmod, mkdir, mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { createServer, request } from "node:http";
import type { AddressInfo } from "node:net";
import { join } from "node:path";
import { afterEach, beforeEach, expect, it, vi } from "vitest";
import { signingKeyPath } from "../src/cli/keys.js";
import { readConfig, saveConfig } from "../src/core/config.js";
import { DEVICE_PORT } from "../src/core/protocol.js";
import { StateStore } from "../src/core/state.js";
import { LocalControl } from "../src/device/control.js";
import { DeviceRegistry } from "../src/device/registry.js";
import { DeviceServer } from "../src/device/server.js";
import { settingsAPI } from "../src/ui/api.js";
import { auditUI } from "../src/ui/audit.js";
import { SESSION_TTL_MS, startUI } from "../src/ui/server.js";
import { DEVICE, deviceHello, deviceSocket, enrollFixture } from "./fixtures/device.js";

let dir: string;
let registry: DeviceRegistry;
let pairing: ReturnType<typeof enrollFixture>;
let server: Awaited<ReturnType<typeof startUI>>;
let origin: string;
let launch: string;
let now: number;

beforeEach(async () => {
  dir = await mkdtemp("/tmp/pebble-ui-test-");
  vi.stubEnv("CLAUDE_CONFIG_DIR", join(dir, "claude"));
  vi.stubEnv("CODEX_HOME", join(dir, "codex"));
  vi.stubEnv("PEBBLE_T3_TOKEN_FILE", join(dir, "t3-token"));
  registry = new DeviceRegistry(dir);
  pairing = enrollFixture(registry);
  now = Date.now();
  server = await startUI({
    port: 0, now: () => now, route: settingsAPI(dir, registry),
    onExchange: () => auditUI(dir, "session.exchange", "ok"),
  });
  const url = new URL(server.url);
  origin = url.origin;
  launch = new URLSearchParams(url.hash.slice(1)).get("token")!;
});

afterEach(async () => {
  await server.close();
  vi.unstubAllEnvs();
  await rm(dir, { recursive: true, force: true });
});

function call(path: string, init?: RequestInit): Promise<Response> {
  return fetch(origin + "/api/" + path, init);
}

function exchange(csrf = launch, requestOrigin = origin) {
  return call("session/exchange", { method: "POST", headers: { Origin: requestOrigin, "X-Pebble-CSRF": csrf } });
}

async function authorized() {
  const result = await exchange();
  expect(result.status).toBe(200);
  const cookie = result.headers.get("Set-Cookie")!.split(";")[0]!;
  const { csrf } = await result.json() as { csrf: string };
  return { cookie, csrf, headers: { Cookie: cookie, Origin: origin, "X-Pebble-CSRF": csrf } };
}

function noCors(response: Response) {
  expect([...response.headers.keys()].filter((header) => header.startsWith("access-control-"))).toEqual([]);
}

it("binds to loopback, exchanges a 128-bit token once, and expires the cookie session after twelve hours", async () => {
  expect(new URL(origin).hostname).toBe("127.0.0.1");
  await expect(startUI({ port: DEVICE_PORT })).rejects.toThrow("separate from the device port");
  expect(launch).toMatch(/^[a-f0-9]{32}$/u);
  expect((await call("overview")).status).toBe(401);
  expect((await exchange("bad")).status).toBe(403);

  const result = await exchange();
  expect(result.status).toBe(200);
  expect(result.headers.get("Set-Cookie")).toMatch(/; Path=\/api; Max-Age=43200; HttpOnly; SameSite=Strict$/u);
  const cookie = result.headers.get("Set-Cookie")!.split(";")[0]!;
  const session = await result.json();
  expect(session).toEqual({ csrf: expect.stringMatching(/^[a-f0-9]{64}$/u) });
  expect(JSON.stringify(session)).not.toContain(launch);
  noCors(result);

  noCors(await exchange());
  expect((await exchange()).status).toBe(403);
  now += SESSION_TTL_MS - 1;
  const live = await call("session", { headers: { Cookie: cookie } });
  expect(await live.json()).toEqual(session);
  now++;
  expect((await call("session", { headers: { Cookie: cookie } })).status).toBe(401);
});

it("enforces the Host, Origin and CSRF checks and sends response protections without CORS", async () => {
  const port = new URL(origin).port;
  const badHost = await new Promise<number | undefined>((resolve, reject) => {
    const req = request(origin + "/api/session", { headers: { Host: `rebind.example.test:${port}` } }, (res) => {
      res.resume();
      resolve(res.statusCode);
    });
    req.once("error", reject);
    req.end();
  });
  expect(badHost).toBe(403);
  expect((await exchange(launch, "https://example.test")).status).toBe(403);

  const auth = await authorized();
  const settings = await call("settings", { headers: auth.headers });
  expect(settings.status).toBe(200);
  noCors(settings);
  expect(settings.headers.get("content-security-policy")).toContain("default-src 'self'; script-src 'self'");
  expect(settings.headers.get("x-frame-options")).toBe("DENY");
  expect(settings.headers.get("referrer-policy")).toBe("no-referrer");

  const invalidHeaders: HeadersInit[] = [
    { Cookie: auth.cookie },
    { ...auth.headers, Origin: `http://localhost:${port}` },
    { Cookie: auth.cookie, Origin: origin },
    { ...auth.headers, "X-Pebble-CSRF": launch },
  ];
  for (const method of ["POST", "PUT", "DELETE"]) {
    for (const headers of invalidHeaders) {
      const denied = await call("settings", { method, headers });
      expect(denied.status).toBe(403);
      noCors(denied);
    }
  }
  const preflight = await call("settings", { method: "OPTIONS", headers: {
    Origin: "https://example.test", "Access-Control-Request-Method": "PUT",
  } });
  expect(preflight.status).toBe(405);
  noCors(preflight);
});

it("projects credential presence without returning keys, token paths, or pairing codes", async () => {
  const t3Token = "synthetic-read-token";
  const operate = "synthetic-operate-token";
  const signing = "synthetic-signing-secret";
  const code = "synthetic-pairing-code";
  const pairedToken = "synthetic-returned-access-token";
  const localUrl = "http://127.0.0.1:22101";
  const remote = createServer(async (req, res) => {
    let body = "";
    for await (const chunk of req) body += chunk;
    const form = new URLSearchParams(body);
    if (req.method !== "POST" || req.url !== "/oauth/token" || form.get("subject_token") !== code) {
      res.writeHead(403).end(code);
      return;
    }
    res.end(JSON.stringify({
      access_token: pairedToken, token_type: "DPoP", expires_in: 3600, scope: form.get("scope"),
      issued_token_type: "urn:ietf:params:oauth:token-type:access_token",
    }));
  }).listen(0, "127.0.0.1");
  try {
    await once(remote, "listening");
    const pairingOrigin = `http://127.0.0.1:${(remote.address() as AddressInfo).port}`;
    const privatePath = join(dir, "t3-token");
    await mkdir(join(dir, "signing"));
    await Promise.all([
      writeFile(privatePath, t3Token, { mode: 0o600 }),
      writeFile(join(dir, "local-operate-token"), operate, { mode: 0o600 }),
      writeFile(signingKeyPath(dir), signing, { mode: 0o600 }),
    ]);
    saveConfig(dir, { environments: [{ id: "local", name: "Local sample", kind: "t3", url: localUrl, tokenFile: privatePath }] });
    const auth = await authorized();
    const headers = { ...auth.headers, "Content-Type": "application/json" };
    const submit = (value: string) => call("environments/pair", { method: "POST", headers, body: JSON.stringify({
      id: "remote", name: "Remote sample", url: pairingOrigin, code: value, scope: "read",
    }) });
    const pair = await submit(code);
    const pairError = await submit("used");
    expect(pair.status).toBe(200);
    expect(pairError.status).toBe(400);
    const responses = await Promise.all([
      call("overview", { headers: auth.headers }), call("settings", { headers: auth.headers }), pair, pairError,
    ].map(async (response) => (await response).text()));
    const audit = await readFile(join(dir, "ui-audit.jsonl"), "utf8");
    for (const privateValue of [t3Token, operate, signing, code, pairedToken, pairing.k_link, pairing.k_admin, privatePath, launch, auth.csrf]) {
      expect(responses.join("\n") + audit).not.toContain(privateValue);
    }
    const overview = JSON.parse(responses[0]!);
    overview.environments[1].origin = "<pairing origin>";
    expect(overview).toMatchInlineSnapshot(`
      {
        "devices": [
          {
            "adminKey": true,
            "board": "round-demo",
            "charging": false,
            "connected": false,
            "grants": [
              "display",
            ],
            "id": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
            "label": "pebble-a1b2",
            "legacy": false,
            "legacyToken": false,
            "linkKey": true,
          },
        ],
        "environments": [
          {
            "configured": true,
            "id": "local",
            "kind": "t3",
            "name": "Local sample",
            "online": false,
            "operateCredential": true,
            "origin": "http://127.0.0.1:22101",
            "readCredential": true,
          },
          {
            "configured": true,
            "id": "remote",
            "kind": "t3",
            "name": "Remote sample",
            "online": false,
            "operateCredential": false,
            "origin": "<pairing origin>",
            "readCredential": true,
          },
        ],
        "online": false,
        "quotas": [],
      }
    `);
    expect(JSON.parse(responses[1]!)).toMatchObject({ signingKey: true });
    expect(JSON.parse(responses[2]!)).toEqual({ ok: true });
    expect(JSON.parse(responses[3]!)).toEqual({ error: "T3 pairing returned HTTP 403" });
    expect(audit.trim().split("\n").map((line) => JSON.parse(line).outcome)).toEqual(["ok", "started", "ok", "started", "failed"]);
  } finally {
    remote.closeAllConnections();
    await new Promise<void>((resolve) => remote.close(() => resolve()));
  }
});

it("validates config mutations atomically and keeps unrelated settings", async () => {
  const auth = await authorized();
  const write = (value: object) => call("settings", {
    method: "PUT", headers: { ...auth.headers, "Content-Type": "application/json" }, body: JSON.stringify(value),
  });
  expect((await write({ device: { brightness: 42, quiet_start: "22:30" }, respond: true })).status).toBe(200);
  expect(readConfig(dir)).toMatchObject({ device: { brightness: 42, volume: 60, quiet_start: "22:30" }, respond: { enabled: true } });
  expect((await write({ device: { brightness: 200 }, respond: false })).status).toBe(400);
  expect((await write({ device: { quiet_start: "25:10" } })).status).toBe(400);
  expect((await write({ adapters: { port: 8787 } })).status).toBe(400);
  expect((await write({ device: JSON.parse('{"__proto__":{"brightness":1}}') })).status).toBe(400);
  expect(readConfig(dir)).toMatchObject({ device: { brightness: 42, quiet_start: "22:30" }, respond: { enabled: true } });
  const auditPath = join(dir, "ui-audit.jsonl");
  expect(await readFile(auditPath, "utf8")).toContain('"action":"settings.update","outcome":"failed"');
  await chmod(auditPath, 0o644);
  expect((await write({ respond: false })).status).toBe(500);
  expect(readConfig(dir).respond.enabled).toBe(true);
});

it("replays and follows filtered logs via SSE and releases the control listener on disconnect", async () => {
  const state = new StateStore();
  const devices = new DeviceServer(registry, state);
  const control = new LocalControl(dir, state, devices);
  const port = await devices.start({ host: "127.0.0.1", port: 0, advertise: false });
  await control.start();
  const socket = deviceSocket(`wss://127.0.0.1:${port}/device`, pairing);
  const stop = new AbortController();
  try {
    await once(socket, "open");
    socket.send(JSON.stringify(deviceHello(pairing)));
    const log = (lvl: string, tag: string, msg: string) => socket.send(JSON.stringify({ t: "log", lvl, tag, msg }));
    log("I", "wifi", "Below filter");
    log("E", "other", "Different tag");
    log("W", "wifi", `Before stream ${pairing.k_link}`);
    await vi.waitFor(() => expect(devices.replayLogs(DEVICE, 0)).toHaveLength(3));

    const auth = await authorized();
    const response = await call(`logs?device=${DEVICE}&level=W&tag=wifi`, {
      headers: auth.headers, signal: AbortSignal.any([stop.signal, AbortSignal.timeout(3000)]),
    });
    expect(response.status).toBe(200);
    expect(response.headers.get("content-type")).toMatch(/^text\/event-stream/u);
    noCors(response);
    const reader = response.body!.pipeThrough(new TextDecoderStream()).getReader();
    let data = "";
    while (!data.includes("Before stream")) {
      const chunk = await reader.read();
      if (chunk.done) throw new Error("SSE ended before replay");
      data += chunk.value;
    }
    log("E", "wifi", "Live event");
    while (!data.includes("Live event")) {
      const chunk = await reader.read();
      if (chunk.done) throw new Error("SSE ended before a live event");
      data += chunk.value;
    }
    const messages = data.split("\n").filter((line) => line.startsWith("data: ")).map((line) => JSON.parse(line.slice(6)));
    expect(messages).toMatchObject([
      { lvl: "W", tag: "wifi", msg: "Before stream [redacted-key]" },
      { lvl: "E", tag: "wifi", msg: "Live event" },
    ]);
    await reader.cancel();
    await vi.waitFor(() => expect(devices.logs.listenerCount("log")).toBe(0));
  } finally {
    stop.abort();
    socket.terminate();
    await control.close();
    await devices.close();
  }
});
