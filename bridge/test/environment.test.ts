import { spawn } from "node:child_process";
import { createHash, createPublicKey, verify } from "node:crypto";
import { once } from "node:events";
import { mkdir, mkdtemp, readFile, rm, stat, truncate, writeFile } from "node:fs/promises";
import { createServer, type IncomingMessage } from "node:http";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { expect, it, vi } from "vitest";
import WebSocket, { WebSocketServer } from "ws";
import { credentialReader } from "../src/adapters/t3/auth.js";
import { envCommand } from "../src/cli/config.js";
import { readConfig, saveConfig } from "../src/core/config.js";
import { record, type BridgeFrame, type Task, type VoiceFrame } from "../src/core/protocol.js";
import { DeviceRegistry } from "../src/device/registry.js";
import { deviceHello, deviceSocket, enrollFixture } from "./fixtures/device.js";
import { WHISPER_MODELS } from "../src/voice/whisper.js";

const ACCESS = "urn:ietf:params:oauth:token-type:access_token";
const BOOTSTRAP = "urn:t3:params:oauth:token-type:environment-bootstrap";
const EXCHANGE = "urn:ietf:params:oauth:grant-type:token-exchange";

function parseProof(request: IncomingMessage, origin: string, token?: string): string {
  const [headerPart, payloadPart, signature] = String(request.headers.dpop).split(".");
  const { typ, alg, jwk } = JSON.parse(Buffer.from(headerPart!, "base64url").toString());
  const claims = JSON.parse(Buffer.from(payloadPart!, "base64url").toString());
  expect({ typ, alg, crv: jwk.crv }).toEqual({ typ: "dpop+jwt", alg: "ES256", crv: "P-256" });
  expect(jwk.d).toBeUndefined();
  expect(claims).toMatchObject({ htu: origin + request.url, htm: request.method, jti: expect.any(String), iat: expect.any(Number) });
  expect(claims.ath).toBe(token && createHash("sha256").update(token).digest("base64url"));
  const key = createPublicKey({ key: jwk, format: "jwk" });
  expect(verify("sha256", Buffer.from(`${headerPart}.${payloadPart}`), { key, dsaEncoding: "ieee-p1363" },
    Buffer.from(signature!, "base64url"))).toBe(true);
  return JSON.stringify(jwk);
}

async function mockT3(id: string, options: { ttl?: number; bearer?: boolean } = {}) {
  let origin: string;
  let protocol = 2;
  const issued = new Map<string, { scope: string; key: string }>();
  const tickets = new Map<string, string>();
  const exchanges: URLSearchParams[] = [];
  const rpcs: { tag: unknown; scope: string; payload: unknown }[] = [];
  const errors: unknown[] = [];
  const codes = new Set<string>();
  const approval = { id: "sample-request", kind: "command" };
  const http = createServer(async (request, response) => {
    try {
      if (request.url === "/.well-known/t3/environment") {
        response.end(JSON.stringify({ environmentId: id, orchestrationProtocolVersion: protocol, future: "opaque-descriptor-field" }));
        return;
      }
      if (request.url === "/oauth/token") {
        expect(request.method).toBe("POST");
        expect(request.headers["content-type"]).toMatch(/^application\/x-www-form-urlencoded/u);
        let body = "";
        for await (const chunk of request) body += chunk;
        const form = new URLSearchParams(body);
        exchanges.push(form);
        expect(form.get("grant_type")).toBe(EXCHANGE);
        expect(form.get("requested_token_type")).toBe(ACCESS);
        const subject = form.get("subject_token")!;
        const key = parseProof(request, origin);
        if (form.get("subject_token_type") === ACCESS) {
          expect(form.has("scope")).toBe(false);
          expect(key).toBe(issued.get(subject)?.key);
        } else {
          expect(form.get("subject_token_type")).toBe(BOOTSTRAP);
          if (!codes.delete(subject)) {
            response.writeHead(401).end("excluded-response-content");
            return;
          }
        }
        const scope = form.get("scope") ?? issued.get(subject)!.scope;
        const token = `synthetic-${id}-${issued.size + 1}`;
        issued.set(token, { scope, key });
        response.end(JSON.stringify({ access_token: token, scope, issued_token_type: ACCESS,
          token_type: options.bearer ? "Bearer" : "DPoP", expires_in: exchanges.length === 1 ? options.ttl ?? 3600 : 3600 }));
        return;
      }
      const [scheme, token] = (request.headers.authorization ?? "").split(" ");
      const credential = token && issued.get(token);
      if (!token || !credential) {
        response.writeHead(401).end();
        return;
      }
      if (options.bearer) expect(scheme).toBe("Bearer");
      else {
        expect(scheme).toBe("DPoP");
        expect(parseProof(request, origin, token)).toBe(credential.key);
      }
      if (request.url === "/api/auth/session") {
        response.end(JSON.stringify({ authenticated: true, permissions: [credential.scope] }));
      } else if (request.url === "/api/auth/websocket-ticket") {
        const ticket = `ticket-${tickets.size + 1}`;
        tickets.set(ticket, credential.scope);
        response.end(JSON.stringify({ ticket }));
      } else response.writeHead(404).end();
    } catch (error) {
      errors.push(error);
      response.writeHead(500).end();
    }
  });
  const wss = new WebSocketServer({ server: http });
  wss.on("connection", (socket, request) => {
    const ticket = new URL(request.url!, origin).searchParams.get("wsTicket") ?? "";
    const scope = tickets.get(ticket) ?? "unknown";
    socket.on("message", (data) => {
      const rpc = record(JSON.parse(data.toString()));
      if (rpc._tag !== "Request") return;
      rpcs.push({ tag: rpc.tag, scope, payload: rpc.payload });
      const chunk = (...values: unknown[]) => socket.send(JSON.stringify({ _tag: "Chunk", requestId: rpc.id, values }));
      if (rpc.tag === "orchestration.subscribeShell") {
        const thread = { id: "sample-thread", projectId: "sample-project", title: "Arrange the cones",
          status: "running", pendingRuntimeRequest: approval };
        const project = { id: "sample-project", title: "Workshop",
          defaultModelSelection: { instanceId: "example", model: "example-model" } };
        chunk({ kind: "snapshot", snapshot: { snapshotSequence: 1, threads: [thread], projects: [project] } }, { kind: "synchronized" });
      } else if (rpc.tag === "orchestration.subscribeThread") {
        chunk({ kind: "snapshot", projection: {
          runtimeRequests: [{ ...approval, status: "pending", responseCapability: { type: "live" } }],
          turnItems: [{ type: "approval_request", requestId: approval.id, requestKind: "command", prompt: "npm test" }],
        } });
      } else if (rpc.tag === "orchestration.dispatchCommand" || rpc.tag === "orchestration.launchThread") {
        const value = { sequence: 2, threadId: record(rpc.payload).threadId };
        socket.send(JSON.stringify({ _tag: "Exit", requestId: rpc.id, exit: { _tag: "Success", value } }));
      }
    });
  });
  http.listen(0, "127.0.0.1");
  await once(http, "listening");
  const address = http.address();
  if (!address || typeof address === "string") throw new Error("Missing mock T3 address");
  origin = `http://127.0.0.1:${address.port}`;
  const disconnect = () => { for (const socket of wss.clients) socket.terminate(); };
  return {
    origin, exchanges, rpcs, errors, codes, disconnect,
    setProtocol: (version: number) => { protocol = version; },
    async close() {
      disconnect();
      await new Promise<void>((resolve) => wss.close(() => resolve()));
      await new Promise<void>((resolve) => http.close(() => resolve()));
    },
  };
}

async function pair(dir: string, env: string, t3: Awaited<ReturnType<typeof mockT3>>, scope?: "operate", name?: string) {
  const codePath = join(dir, "code");
  const code = `example-code-${t3.exchanges.length}`;
  t3.codes.add(code);
  await writeFile(codePath, `${code}\n`, { mode: 0o600 });
  await envCommand(dir, ["pair", env, "--url", t3.origin, "--code-file", codePath,
    ...(scope ? ["--scope", scope] : []), ...(name ? ["--name", name] : [])], () => {});
}

it("pairs via form POST, renews a DPoP credential once, and keeps the private data off stdout and out of config", async () => {
  const t3 = await mockT3("sample", { ttl: 60 });
  const dir = await mkdtemp(join(tmpdir(), "pebble-pair-"));
  const stdout = vi.spyOn(process.stdout, "write").mockImplementation(() => true);
  try {
    await pair(dir, "devbox", t3, undefined, "Sample devbox");
    await pair(dir, "devbox", t3, "operate");
    const base = new URL(t3.origin);
    const path = join(dir, "devbox-token");
    const read = credentialReader(path, "orchestration:read");
    const refreshed = await Promise.all([read(base, AbortSignal.timeout(5000)), read(base, AbortSignal.timeout(5000))]);
    expect(refreshed).toEqual(Array.from({ length: 2 }, () => expect.objectContaining({ token: "synthetic-sample-3" })));
    expect(t3.exchanges.map((form) => [form.get("subject_token_type"), form.get("scope")])).toEqual([
      [BOOTSTRAP, "orchestration:read"], [BOOTSTRAP, "orchestration:operate"], [ACCESS, null],
    ]);
    expect((await stat(path)).mode & 0o777).toBe(0o600);
    expect((await stat(join(dir, "devbox-operate-token"))).mode & 0o777).toBe(0o600);
    expect(readConfig(dir).environments).toContainEqual(expect.objectContaining({ id: "devbox", name: "Sample devbox", url: t3.origin }));
    expect(await readFile(join(dir, "config.json"), "utf8")).not.toMatch(/example-code|synthetic-sample|PRIVATE KEY/u);
    expect(stdout.mock.calls).toEqual([["Paired devbox with read scope.\n"], ["Paired devbox with operate scope.\n"]]);
    expect(t3.errors).toEqual([]);
    await expect(read(new URL("https://sample.example"), AbortSignal.timeout(5000))).rejects.toThrow("different URL");
    const original = await readFile(path, "utf8");
    await expect(envCommand(dir, ["pair", "devbox", "--url", t3.origin, "--code-file", join(dir, "code")], () => {}))
      .rejects.toThrow("T3 pairing returned HTTP 401");
    expect(await readFile(path, "utf8")).toBe(original);
    await expect(envCommand(dir, ["pair", "elsewhere", "--url", "http://example.test", "--code-file", join(dir, "code")], () => {}))
      .rejects.toThrow("HTTPS origin");
  } finally {
    stdout.mockRestore();
    await t3.close();
    await rm(dir, { recursive: true, force: true });
  }
});

it("routes approvals and voice to each paired environment using only its operate credential", async () => {
  const upstream = await Promise.all([mockT3("sample-a", { bearer: true }), mockT3("sample-b")]);
  const root = await mkdtemp(join(tmpdir(), "pebble-environment-"));
  const dir = join(root, "agentpebble");
  let daemon: ReturnType<typeof spawn> | undefined;
  let device: WebSocket | undefined;
  try {
    saveConfig(dir, { environments: [], respond: { enabled: true }, voice: { enabled: true }, quotas: { codexAppServer: false } });
    const models = join(dir, "models");
    await mkdir(models);
    const model = join(models, "ggml-base.en.bin");
    await writeFile(model, "");
    await truncate(model, WHISPER_MODELS["base.en"].bytes);
    await writeFile(join(root, "whisper-cli"), "#!/bin/sh\nprintf 'Start the cone tests.\\n'\n", { mode: 0o700 });
    await pair(dir, "first", upstream[0]!);
    await pair(dir, "first", upstream[0]!, "operate");
    await pair(dir, "devbox", upstream[1]!);
    await pair(dir, "devbox", upstream[1]!, "operate");
    const registry = new DeviceRegistry(dir);
    const pairing = enrollFixture(registry, ["display", "respond", "voice"]);
    daemon = spawn(process.execPath, ["--import", "tsx", "src/cli/main.ts", "run", "--listen", "127.0.0.1", "--port", "0", "--no-mdns"],
      { env: { ...process.env, XDG_CONFIG_HOME: root, PATH: `${root}:${process.env.PATH ?? ""}` }, stdio: ["ignore", "pipe", "pipe"] });
    let output = "";
    let diagnostics = "";
    daemon.stdout?.on("data", (data) => { output += data.toString(); });
    daemon.stderr?.on("data", (data) => { diagnostics += data.toString(); });
    await vi.waitFor(() => expect(output).toMatch(/listening on port \d+/u));
    const port = /listening on port (\d+)/u.exec(output)![1];
    device = deviceSocket(`wss://127.0.0.1:${port}/device`, pairing);
    const tasks = new Map<string, Task>();
    let envs: Extract<BridgeFrame, { t: "state" }>["envs"] = [];
    const results: Extract<BridgeFrame, { t: "respond.result" }>[] = [];
    const voice: VoiceFrame[] = [];
    device.on("message", (data) => {
      const frame = JSON.parse(data.toString()) as BridgeFrame;
      if (frame.t === "state") {
        envs = frame.envs;
        tasks.clear();
        for (const task of frame.tasks) tasks.set(task.id, task);
      } else if (frame.t === "task") tasks.set(frame.task.id, frame.task);
      else if (frame.t === "task.del") tasks.delete(frame.id);
      else if (frame.t === "respond.result") results.push(frame);
      else if (frame.t === "voice.transcript" || frame.t === "voice.result") voice.push(frame);
    });
    await once(device, "open");
    device.send(JSON.stringify(deviceHello(pairing)));
    const taskFor = (env: string) => [...tasks.values()].find((task) => task.env === env);
    const dispatches = (index: number) => upstream[index]!.rpcs.filter(({ tag }) =>
      tag === "orchestration.dispatchCommand" || tag === "orchestration.launchThread");
    await vi.waitFor(() => {
      expect(taskFor("first")?.request?.options).toBeDefined();
      expect(taskFor("devbox")?.request?.options).toBeDefined();
    });
    const offlineTask = taskFor("first")!;
    upstream[0]!.setProtocol(3);
    upstream[0]!.disconnect();
    await vi.waitFor(() => {
      expect(envs).toEqual(expect.arrayContaining([
        expect.objectContaining({ id: "first", online: false }), expect.objectContaining({ id: "devbox", online: true }),
      ]));
      expect(taskFor("first")?.request?.options).toBeUndefined();
      expect(taskFor("devbox")?.request?.options).toBeDefined();
    });
    device.send(JSON.stringify({ t: "respond", task: offlineTask.id, request: offlineTask.request?.id, offer: offlineTask.request?.offer, option: "accept" }));
    await vi.waitFor(() => expect(results[0]).toMatchObject({ ok: false }));
    const task = taskFor("devbox")!;
    device.send(JSON.stringify({ t: "respond", task: task.id, request: task.request?.id, offer: task.request?.offer, option: "accept" }));
    await vi.waitFor(() => expect(results[1]).toMatchObject({ ok: true }));
    expect(dispatches(0)).toEqual([]);
    expect(dispatches(1)).toEqual([expect.objectContaining({ scope: "orchestration:operate", payload: expect.objectContaining({
      threadId: "sample-thread", requestId: "sample-request", decision: "accept",
    }) })]);
    await vi.waitFor(() => expect(diagnostics).toContain("[first] T3 orchestration protocol version mismatch"), { timeout: 2000 });
    expect(diagnostics).not.toMatch(/opaque-descriptor-field|example-code|synthetic-sample/u);
    upstream[0]!.setProtocol(2);
    await vi.waitFor(() => {
      expect(envs.find(({ id }) => id === "first")?.online).toBe(true);
      expect(taskFor("first")?.request?.options).toBeDefined();
    }, { timeout: 3000 });
    const requestVoice = (id: string, target?: string) => {
      device!.send(JSON.stringify({ t: "voice.start", id, mode: "auto", task: target }));
      device!.send(Buffer.alloc(1280));
      device!.send(JSON.stringify({ t: "voice.end", id }));
    };
    requestVoice("v_1", task.id);
    await vi.waitFor(() => expect(voice[0]).toMatchObject({ t: "voice.transcript", intent: "reply", actions: [{ id: "send" }] }));
    const reply = voice[0];
    device.send(JSON.stringify({ t: "voice.confirm", id: "v_1", action: "send",
      offer: reply?.t === "voice.transcript" ? reply.offer : undefined }));
    await vi.waitFor(() => expect(voice[1]).toMatchObject({ t: "voice.result", ok: true }));
    requestVoice("v_2");
    await vi.waitFor(() => expect(voice[2]).toMatchObject({ t: "voice.transcript", intent: "new",
      projects: [{ name: "first: Workshop" }, { name: "devbox: Workshop" }] }));
    const offer = voice[2];
    const project = offer?.t === "voice.transcript" ? offer.projects?.[1]?.id : undefined;
    device.send(JSON.stringify({ t: "voice.confirm", id: "v_2", action: "start", project, offer: offer?.t === "voice.transcript" ? offer.offer : undefined }));
    await vi.waitFor(() => expect(voice[3]).toMatchObject({ t: "voice.result", ok: true }));
    expect(dispatches(0)).toEqual([]);
    expect(dispatches(1).slice(1)).toEqual([
      expect.objectContaining({ scope: "orchestration:operate", tag: "orchestration.dispatchCommand",
        payload: expect.objectContaining({ type: "message.dispatch", text: "Start the cone tests." }) }),
      expect.objectContaining({ scope: "orchestration:operate", tag: "orchestration.launchThread",
        payload: expect.objectContaining({ projectId: "sample-project" }) }),
    ]);
    expect(upstream.flatMap(({ rpcs }) => rpcs).filter(({ tag }) => String(tag).includes("subscribe"))
      .every(({ scope }) => scope === "orchestration:read")).toBe(true);
    expect(upstream.flatMap(({ errors }) => errors)).toEqual([]);
  } finally {
    device?.terminate();
    if (daemon && daemon.exitCode === null && daemon.signalCode === null) {
      const stopped = once(daemon, "exit");
      daemon.kill("SIGTERM");
      await stopped;
    }
    await Promise.all(upstream.map((t3) => t3.close()));
    await rm(root, { recursive: true, force: true });
  }
}, 8000);
