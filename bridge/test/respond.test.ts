import { once } from "node:events";
import { mkdtemp, rm } from "node:fs/promises";
import { createServer } from "node:http";
import { WebSocketServer } from "ws";
import { expect, it, vi } from "vitest";
import { T3Adapter } from "../src/adapters/t3/index.js";
import { record } from "../src/core/protocol.js";
import type { BridgeFrame, Task, VoiceFrame, VoiceMode } from "../src/core/protocol.js";
import { StateStore } from "../src/core/state.js";
import { DeviceRegistry, type DeviceGrant } from "../src/device/registry.js";
import { DeviceServer } from "../src/device/server.js";
import { VoiceSessions } from "../src/voice/session.js";

import { DEVICE, deviceHello, deviceSocket, enrollFixture } from "./fixtures/device.js";
const READ = "synthetic-read";
const OPERATE = "synthetic-operate";
const THREAD = "thread-example";
const approval = { id: "request-approval", kind: "command" };
const question = { id: "request-question", kind: "user_input" };
const freeText = { id: "request-text", kind: "user_input" };
const basicApproval = { id: "request-basic", kind: "file-change" };
const PROJECT = "project-workshop";
const projects = [
  { id: PROJECT, title: "Workshop", updatedAt: "2026-01-01T00:00:00Z",
    defaultModelSelection: { instanceId: "instance-example", model: "model-example" } },
  ...Array.from({ length: 7 }, (_, index) => ({
    id: `project-${index}`, title: `Project ${index}`,
    updatedAt: `2026-01-0${index + 2}T00:00:00Z`,
  })),
];

async function fixture(config: { launchModel?: string; fallback?: boolean; codexReady?: boolean; models?: string[]; enabled?: boolean; token?: string; reject?: boolean; voice?: string; respond?: boolean; grants?: DeviceGrant[] } = {}) {
  const options = { enabled: true, token: OPERATE as string | undefined, reject: false, ...config };
  const tickets = new Map<string, string>();
  const credentials: [string, string][] = [];
  const calls: { credential: string; tag: unknown; payload: unknown }[] = [];
  const audit: unknown[] = [];
  const notices: string[] = [];
  const dir = await mkdtemp("/tmp/pebble-respond-");
  let pending: { id: string; kind: string } | null = approval;
  let sequence = 0;
  let shell: ((event: unknown) => void) | undefined;
  let detail: ((event: unknown) => void) | undefined;
  const runtime = ({ id, kind }: NonNullable<typeof pending>, status = "pending") => ({
    id, kind, status, responseCapability: { type: "live" },
  });
  const turnItem = ({ id, kind }: NonNullable<typeof pending>) => kind !== "user_input"
    ? { type: "approval_request", requestId: id, requestKind: kind, prompt: id === basicApproval.id ? "src/demo.ts" : "npm test", options: id === basicApproval.id ? undefined :
        ["accept", "decline", "acceptForSession", "acceptAlways", "cancel"].map((decision) => ({ decision })) }
    : { type: "user_input_request", requestId: id, questions: [{
      id: "colour", question: "Which colour?", options: id === freeText.id ? [] : [
        { label: "Blue", value: "blue-1" }, { label: "Orange" },
      ],
    }] };
  const thread = () => ({
    id: THREAD, title: "Arrange the cones", projectId: PROJECT, status: "running", pendingRuntimeRequest: pending,
  });
  const http = createServer((request, response) => {
    const path = request.url ?? "";
    const bearer = (request.headers.authorization ?? "").replace(/^Bearer /u, "");
    if (bearer) credentials.push([path, bearer]);
    if (path === "/.well-known/t3/environment") {
      response.end(JSON.stringify({ environmentId: "synthetic-environment", orchestrationProtocolVersion: 2 }));
    } else if (path === "/api/auth/session") {
      response.end(JSON.stringify({ authenticated: true, scopes: [bearer === OPERATE ? "orchestration:operate" : "orchestration:read"] }));
    } else if (path === "/api/auth/websocket-ticket" && (bearer === READ || bearer === OPERATE)) {
      const ticket = String(tickets.size + 1);
      tickets.set(ticket, bearer);
      response.end(JSON.stringify({ ticket }));
    } else response.writeHead(401).end();
  });
  const t3 = new WebSocketServer({ server: http });
  t3.on("connection", (socket, request) => {
    const credential = tickets.get(new URL(request.url ?? "/", "http://localhost").searchParams.get("wsTicket") ?? "") ?? "";
    socket.on("message", (data) => {
      const rpc = record(JSON.parse(data.toString()));
      if (rpc._tag !== "Request") return;
      calls.push({ credential, tag: rpc.tag, payload: rpc.payload });
      const send = (...values: unknown[]) => socket.send(JSON.stringify({ _tag: "Chunk", requestId: rpc.id, values }));
      if (rpc.tag === "orchestration.subscribeShell") {
        shell = send;
        const rows = config.launchModel ? [{ ...projects[0], defaultModelSelection: {
          instanceId: "opencode", model: config.launchModel, options: { example: true },
        } }] : projects;
        send({ kind: "snapshot", snapshot: { snapshotSequence: sequence, threads: [thread()], projects: rows } }, { kind: "synchronized" });
      } else if (rpc.tag === "subscribeServerConfig") {
        send({ type: "snapshot", config: { settings: { defaultRuntimeMode: "approval-required" }, providers: config.launchModel ? [
          { instanceId: "opencode", enabled: true, models: config.models?.map(slug => ({ slug })) },
          { instanceId: "codex", driver: "codex", enabled: true, status: "ready",
            auth: { status: config.codexReady ? "authenticated" : "signed-out" },
            models: [{ slug: "first" }, { slug: "preferred", isDefault: true }] },
        ] : config.models
          ? [{ instanceId: "instance-example", enabled: true, models: config.models.map(slug => ({ slug })) }]
          : [] } });
      } else if (rpc.tag === "orchestration.subscribeThread") {
        detail = send;
        send({ kind: "snapshot", projection: { runtimeRequests: pending ? [runtime(pending)] : [],
          turnItems: pending ? [turnItem(pending)] : [] } });
      } else if (rpc.tag === "orchestration.dispatchCommand" || rpc.tag === "orchestration.launchThread") {
        if (options.reject) {
          socket.send(JSON.stringify({ _tag: "Exit", requestId: rpc.id, exit: { _tag: "Failure", cause: { diagnostic: "Private diagnostic" } } }));
          return;
        }
        const value = { sequence: ++sequence, threadId: record(rpc.payload).threadId };
        socket.send(JSON.stringify({ _tag: "Exit", requestId: rpc.id, exit: { _tag: "Success", value } }));
      }
    });
  });
  http.listen(0, "127.0.0.1");
  await once(http, "listening");
  const info = http.address();
  if (!info || typeof info === "string") throw new Error("No test T3 address");

  const state = new StateStore();
  const control = new AbortController();
  const adapter = new T3Adapter({
    id: "local", name: "Local", url: `http://127.0.0.1:${info.port}`,
    token: async () => READ, operateToken: async () => options.enabled ? options.token : undefined,
    respondEnabled: () => options.respond ?? true,
    codexFallback: () => config.fallback === true,
  });
  const registry = new DeviceRegistry(dir);
  const pairing = enrollFixture(registry, config.grants ?? ["display", "respond", "voice"]);
  const voice = new VoiceSessions({
    task: (id) => state.task(id),
    prepareTask: (id, signal) => adapter.prepareVoiceTask(id, signal),
    question: (id) => adapter.voiceQuestion(id),
    canAct: (id) => adapter.canVoiceAct(id),
    projects: (id) => adapter.voiceProjects(id),
    status: () => state.current,
    dispatch: (action, text, canSend, signal) => adapter.dispatchVoice(action, text, canSend, signal),
  }, { available: () => false, synthesize: async () => Buffer.alloc(0) }, (line) => audit.push(JSON.parse(line)), (message) => notices.push(message));
  const transcribe = vi.fn().mockResolvedValue(config.voice);
  if (config.voice) voice.configure({ available: () => true, transcribe });
  const devices = new DeviceServer(registry, state, (line) => audit.push(JSON.parse(line)), {
    respond: (input, canSend) => options.enabled ? adapter.respond(input, canSend) : Promise.resolve("disabled"),
    voice, notifyAction: (message) => notices.push(message),
  });
  const port = await devices.start({ host: "127.0.0.1", port: 0, advertise: false });
  const socket = deviceSocket(`wss://127.0.0.1:${port}/device`, pairing);
  let current: Task | undefined;
  let hello: Extract<BridgeFrame, { t: "hello" }> | undefined;
  const voiceFrames: VoiceFrame[] = [];
  const results: Extract<BridgeFrame, { t: "respond.result" }>[] = [];
  socket.on("message", (data) => {
    const frame = JSON.parse(data.toString()) as BridgeFrame;
    if (frame.t === "hello") hello = frame;
    else if (frame.t === "state") current = frame.tasks[0];
    else if (frame.t === "task") current = frame.task;
    else if (frame.t === "task.del") current = undefined;
    else if (frame.t === "respond.result") results.push(frame);
    else if (frame.t === "voice.transcript" || frame.t === "voice.reply" || frame.t === "voice.result") voiceFrames.push(frame);
  });
  await once(socket, "open");
  socket.send(JSON.stringify(deviceHello(pairing)));
  const running = adapter.run((event) => devices.publish(state.apply(adapter.id, event)), control.signal);

  return {
    calls, results, audit, notices, credentials, state, t3, transcribe, voiceFrames,
    hello: () => hello,
    canAct: () => current && adapter.canVoiceAct(current.id),
    question: () => current && adapter.voiceQuestion(current.id),
    current: () => current,
    voiceRequest(id: string, mode: VoiceMode, task?: string) {
      socket.send(JSON.stringify({ t: "voice.start", id, mode, task }));
      socket.send(Buffer.from([1, 2, 3, 4]));
      socket.send(JSON.stringify({ t: "voice.end", id }));
    },
    voiceConfirm(id: string, action: string, project?: string) {
      const transcript = voiceFrames.find((frame): frame is Extract<VoiceFrame, { t: "voice.transcript" }> =>
        frame.t === "voice.transcript" && frame.id === id);
      socket.send(JSON.stringify({ t: "voice.confirm", id, action, project, offer: transcript?.offer }));
    },
    removeProject(id: string) {
      shell?.({ kind: "project.removed", sequence: ++sequence, projectId: id });
    },
    projectAvailable: (id: string) => adapter.voiceProjects(current?.id).some((project) => project.id === id),
    revokeVoice: () => registry.setGrant(DEVICE, "voice", false),
    changeQuestion: (prompt: string) => detail?.({ kind: "event", event: { type: "turn-item.updated", payload: {
      type: "user_input_request", requestId: freeText.id, questions: [{ id: "colour", question: prompt, options: [] }],
    } } }),
    respond: (task: Task, option: string) => socket.send(JSON.stringify({
      t: "respond", task: task.id, request: task.request?.id, option, offer: task.request?.offer,
    })),
    async revokeDevice() {
      registry.update(({ devices }) => devices.delete(DEVICE));
      return { closed: once(socket, "close") };
    },
    changeApproval(prompt?: string) {
      if (!pending) throw new Error("No pending request");
      detail?.({ kind: "event", event: { type: "turn-item.updated", payload: { ...turnItem(pending), prompt } } });
    },
    expire() {
      if (!pending) throw new Error("No pending request");
      detail?.({ kind: "event", event: { type: "runtime-request.updated", payload: runtime(pending, "expired") } });
    },
    replace(next: typeof pending) {
      pending = next;
      if (next) {
        // T3 can emit the turn item and request in either order.
        detail?.({ kind: "event", event: { type: "turn-item.updated", payload: turnItem(next) } });
        detail?.({ kind: "event", event: { type: "runtime-request.updated", payload: runtime(next) } });
      }
      shell?.({ kind: "thread.updated", sequence: ++sequence, location: "active", thread: thread() });
    },
    async close() {
      socket.terminate();
      control.abort();
      await Promise.all([running, devices.close()]);
      for (const client of t3.clients) client.terminate();
      await new Promise<void>((resolve) => t3.close(() => resolve()));
      await new Promise<void>((resolve) => http.close(() => resolve()));
      await rm(dir, { force: true, recursive: true });
    },
  };
}

it("dispatches only offered choices via a separate operate connection and audits opaque ids", async () => {
  const demo = await fixture();
  try {
    await vi.waitFor(() => expect(demo.current()?.request?.options).toEqual([
      { id: "accept", label: "Approve" }, { id: "decline", label: "Deny" },
    ]));
    const task = demo.current()!;
    demo.respond(task, "always");
    await vi.waitFor(() => expect(demo.results[0]).toMatchObject({ ok: false, error: "invalid option" }));
    demo.respond(task, "accept");
    demo.respond(task, "accept");
    await vi.waitFor(() => expect(demo.results.filter(({ ok }) => ok)).toHaveLength(1));
    expect(demo.results.some((result) => !result.ok && result.error === "expired")).toBe(true);
    const dispatched = demo.calls.filter(({ tag }) => tag === "orchestration.dispatchCommand");
    expect(dispatched).toEqual([{ credential: OPERATE, tag: "orchestration.dispatchCommand", payload: {
      type: "runtime-request.respond", commandId: expect.stringMatching(/^[a-f0-9-]{36}$/u),
      threadId: THREAD, requestId: approval.id, decision: "accept",
    } }]);
    expect(demo.calls.filter(({ tag }) => tag !== "orchestration.dispatchCommand").every(({ credential }) => credential === READ)).toBe(true);
    expect(demo.audit).toContainEqual({
      t: "respond.audit", at: expect.any(Number), device: DEVICE, task: task.id, option: "accept", outcome: "ok",
    });
    expect(demo.notices).toEqual(["Device approval: sent"]);
    expect(JSON.stringify(demo.audit)).not.toMatch(/acceptAlways|Arrange the cones|request-approval|synthetic-operate/u);
    demo.replace(null);
    await vi.waitFor(() => expect(demo.current()?.request).toBeUndefined());
    demo.respond(task, "accept");
    await vi.waitFor(() => expect(demo.results[3]).toMatchObject({ ok: false, error: "expired" }));
    expect(demo.calls.filter(({ tag }) => tag === "orchestration.dispatchCommand")).toHaveLength(1);
  } finally {
    await demo.close();
  }
});

it("dispatches a single-choice question with the exact question ID and provider value", async () => {
  const demo = await fixture();
  try {
    await vi.waitFor(() => expect(demo.current()?.request?.options).toBeDefined());
    demo.replace(question);
    await vi.waitFor(() => expect(demo.current()?.request?.options?.map(({ label }) => label)).toEqual(["Blue", "Orange"]));
    const task = demo.current()!;
    const option = task.request!.options![0]!;
    expect(option.id).toMatch(/^o_[a-f0-9]{22}$/u);
    demo.respond(task, option.id);
    await vi.waitFor(() => expect(demo.results[0]).toMatchObject({ ok: true }));
    expect(demo.calls.find(({ tag }) => tag === "orchestration.dispatchCommand")?.payload).toEqual({
      type: "runtime-request.respond", commandId: expect.any(String), threadId: THREAD, requestId: question.id,
      answers: { colour: "blue-1" },
    });
    demo.replace(freeText);
    await vi.waitFor(() => expect(demo.current()?.request?.id).not.toBe(task.request?.id));
    expect(demo.current()?.request).toMatchObject({ kind: "question" });
    expect(demo.current()?.request?.options).toBeUndefined();
    demo.replace(basicApproval);
    await vi.waitFor(() => expect(demo.current()?.request?.options?.map(({ id }) => id)).toEqual(["accept", "decline"]));
  } finally {
    await demo.close();
  }
});

it("rejects expiry seen on the detail stream before the shell catches up", async () => {
  const demo = await fixture();
  try {
    await vi.waitFor(() => expect(demo.current()?.request?.options).toBeDefined());
    const task = demo.current()!;
    demo.expire();
    await vi.waitFor(() => expect(demo.current()?.request?.options).toBeUndefined());
    demo.respond(task, "accept");
    await vi.waitFor(() => expect(demo.results[0]).toMatchObject({ ok: false, error: "expired" }));
    expect(demo.calls.every(({ credential }) => credential === READ)).toBe(true);
  } finally {
    await demo.close();
  }
});

it("runs voice reply, answer and new over the device socket with the separate operate credential", async () => {
  const prompt = "Please use the blue cones.";
  const demo = await fixture({ voice: prompt, respond: false });
  try {
    await vi.waitFor(() => expect(demo.canAct()).toBe(true));
    expect(demo.hello()?.voice).toEqual({ stt: true, tts: false, actions: ["reply", "answer", "status", "new"] });
    const task = demo.current()!;
    expect(task.request?.options).toBeUndefined();
    demo.voiceRequest("v_reply", "auto", task.id);
    await vi.waitFor(() => expect(demo.voiceFrames[0]).toMatchObject({
      t: "voice.transcript", intent: "reply", text: prompt, actions: [{ id: "send" }],
    }));
    expect(demo.calls.filter(({ credential }) => credential === OPERATE)).toHaveLength(0);
    demo.voiceConfirm("v_reply", "send");
    await vi.waitFor(() => expect(demo.voiceFrames[1]).toMatchObject({ t: "voice.result", ok: true }));
    expect(demo.transcribe).toHaveBeenCalledWith(Buffer.from([1, 2, 3, 4]), expect.any(AbortSignal));

    demo.replace(freeText);
    await vi.waitFor(() => expect(demo.question()).toBeDefined());
    demo.voiceRequest("v_answer", "auto", task.id);
    await vi.waitFor(() => expect(demo.voiceFrames[2]).toMatchObject({
      t: "voice.transcript", intent: "answer", actions: [{ id: "answer" }],
    }));
    demo.voiceConfirm("v_answer", "answer");
    await vi.waitFor(() => expect(demo.voiceFrames[3]).toMatchObject({ t: "voice.result", ok: true }));

    demo.voiceRequest("v_new", "new", task.id);
    await vi.waitFor(() => expect(demo.voiceFrames[4]).toMatchObject({ t: "voice.transcript", intent: "new" }));
    const offer = demo.voiceFrames[4];
    if (offer?.t !== "voice.transcript") throw new Error("Missing project offer");
    expect(offer.projects?.map(({ name }) => name)).toEqual(["Workshop", "Project 6", "Project 5", "Project 4", "Project 3", "Project 2"]);
    demo.voiceConfirm("v_new", "start", offer.projects![0]!.id);
    await vi.waitFor(() => expect(demo.voiceFrames[5]).toMatchObject({ t: "voice.result", ok: true }));

    expect(demo.calls.filter(({ credential }) => credential === OPERATE)).toEqual([
      { credential: OPERATE, tag: "orchestration.dispatchCommand", payload: {
        type: "message.dispatch", commandId: expect.any(String), threadId: THREAD, messageId: expect.any(String),
        text: prompt, attachments: [], createdBy: "user", creationSource: "mobile",
        dispatchMode: { type: "start_immediately" }, deliveryIntent: "auto",
      } },
      { credential: OPERATE, tag: "orchestration.dispatchCommand", payload: {
        type: "runtime-request.respond", commandId: expect.any(String), threadId: THREAD, requestId: freeText.id,
        answers: { colour: prompt },
      } },
      { credential: OPERATE, tag: "orchestration.launchThread", payload: {
        commandId: expect.any(String), threadId: expect.any(String), projectId: PROJECT, creationSource: "mobile",
        title: "Voice task", generateTitle: false, modelSelection: { instanceId: "instance-example", model: "model-example" },
        runtimeMode: "approval-required", interactionMode: "default", workspaceStrategy: { type: "root" },
        initialMessage: { messageId: expect.any(String), text: prompt, attachments: [] },
      } },
    ]);
    expect(JSON.stringify(demo.audit)).not.toContain(prompt);
    expect(demo.audit).toEqual(["reply", "answer", "new"].map((action) => ({
      t: "voice.audit", at: expect.any(Number), task: task.id, action, outcome: "ok",
    })));
  } finally {
    await demo.close();
  }
});

it("rejects a removed project even if it was originally offered", async () => {
  const demo = await fixture({ voice: "Start the project tests." });
  try {
    await vi.waitFor(() => expect(demo.canAct()).toBe(true));
    demo.voiceRequest("v_new", "new", demo.current()!.id);
    await vi.waitFor(() => expect(demo.voiceFrames[0]).toMatchObject({ t: "voice.transcript", intent: "new" }));
    const offer = demo.voiceFrames[0];
    if (offer?.t !== "voice.transcript") throw new Error("Missing project offer");
    const id = offer.projects![0]!.id;
    demo.removeProject(PROJECT);
    await vi.waitFor(() => expect(demo.projectAvailable(id)).toBe(false));
    demo.voiceConfirm("v_new", "start", id);
    await vi.waitFor(() => expect(demo.voiceFrames[1]).toMatchObject({ t: "voice.result", ok: false, error: "project expired" }));
    expect(demo.calls.every(({ credential }) => credential === READ)).toBe(true);
  } finally {
    await demo.close();
  }
});

it("refuses a voice mutation if the device grant is missing or revoked after transcription", async () => {
  const demo = await fixture({ voice: "Please use the blue cones." });
  try {
    await vi.waitFor(() => expect(demo.canAct()).toBe(true));
    const task = demo.current()!;
    demo.voiceRequest("v_1", "auto", task.id);
    await vi.waitFor(() => expect(demo.voiceFrames[0]).toMatchObject({
      t: "voice.transcript", actions: [{ id: "send" }],
    }));
    await demo.revokeVoice();
    demo.voiceConfirm("v_1", "send");
    await vi.waitFor(() => expect(demo.voiceFrames[1]).toMatchObject({ t: "voice.result", ok: false, error: "voice grant required" }));
    demo.voiceRequest("v_2", "auto", task.id);
    await vi.waitFor(() => expect(demo.voiceFrames[2]).toMatchObject({ t: "voice.transcript", actions: [] }));
    demo.voiceConfirm("v_2", "send");
    expect(demo.calls.every(({ credential }) => credential === READ)).toBe(true);
  } finally {
    await demo.close();
  }
});

it("rejects an answer when the question changes without changing its request or question ID", async () => {
  const demo = await fixture({ voice: "Please use the blue cones." });
  try {
    await vi.waitFor(() => expect(demo.canAct()).toBe(true));
    demo.replace(freeText);
    await vi.waitFor(() => expect(demo.question()).toBeDefined());
    const question = demo.question();
    demo.voiceRequest("v_1", "auto", demo.current()!.id);
    await vi.waitFor(() => expect(demo.voiceFrames[0]).toMatchObject({
      t: "voice.transcript", intent: "answer", actions: [{ id: "answer" }],
    }));
    demo.changeQuestion("Which cones should be discarded?");
    await vi.waitFor(() => expect(demo.question()).not.toBe(question));
    demo.voiceConfirm("v_1", "answer");
    await vi.waitFor(() => expect(demo.voiceFrames[1]).toMatchObject({ t: "voice.result", ok: false, error: "question expired" }));
    expect(demo.calls.every(({ credential }) => credential === READ)).toBe(true);
  } finally {
    await demo.close();
  }
});

it("can answer status without an operate token and leaves the device transcript in memory", async () => {
  const demo = await fixture({ voice: "What needs me?", token: undefined, grants: ["display"] });
  try {
    await vi.waitFor(() => expect(demo.current()?.request).toBeDefined());
    expect(demo.hello()?.voice?.actions).toEqual(["status"]);
    demo.voiceRequest("v_status", "auto");
    await vi.waitFor(() => expect(demo.voiceFrames).toEqual([
      { t: "voice.transcript", id: "v_status", text: "What needs me?", intent: "status", actions: [] },
      { t: "voice.reply", id: "v_status", text: "One task needs attention. Arrange the cones." },
    ]));
    expect(demo.calls.every(({ credential }) => credential === READ)).toBe(true);
    expect(demo.audit).toEqual([]);
  } finally {
    await demo.close();
  }
});

it("rechecks device pairing before acting on an option from an existing connection", async () => {
  const demo = await fixture();
  try {
    await vi.waitFor(() => expect(demo.current()?.request?.options).toBeDefined());
    const { closed } = await demo.revokeDevice();
    demo.respond(demo.current()!, "accept");
    await expect(closed).resolves.toMatchObject([1006, expect.any(Buffer)]);
    expect(demo.calls.every(({ credential }) => credential === READ)).toBe(true);
  } finally {
    await demo.close();
  }
});

it.each([
  { description: "disabled config", enabled: false, token: OPERATE },
  { description: "missing operate token", enabled: true, token: undefined },
  { description: "read-only token substituted for operate", enabled: true, token: READ },
])("advertises no options and refuses responses with $description", async ({ enabled, token }) => {
  const demo = await fixture({ enabled, token });
  try {
    await vi.waitFor(() => {
      expect(demo.current()?.request).toBeDefined();
      expect(demo.state.current.envs[0]?.online).toBe(true);
      expect(demo.calls.some(({ tag }) => tag === "orchestration.subscribeThread")).toBe(true);
      if (enabled && token) expect(demo.credentials).toContainEqual(["/api/auth/session", token]);
    });
    expect(demo.current()?.request?.options).toBeUndefined();
    demo.respond(demo.current()!, "accept");
    await vi.waitFor(() => expect(demo.results[0]).toMatchObject({ ok: false, error: "expired" }));
    expect(demo.calls.every(({ credential }) => credential === READ)).toBe(true);
  } finally {
    await demo.close();
  }
});

it("returns a sanitized error when T3 rejects dispatch and rate-limits device retries", async () => {
  const demo = await fixture({ reject: true });
  try {
    await vi.waitFor(() => expect(demo.current()?.request?.options).toBeDefined());
    const task = demo.current()!;
    demo.respond(task, "accept");
    await vi.waitFor(() => expect(demo.results[0]).toMatchObject({ ok: false, error: "dispatch failed" }));
    for (let index = 0; index < 6; index++) demo.respond(task, "bogus");
    await vi.waitFor(() => expect(demo.results.filter((result) => !result.ok && result.error === "rate limited")).toHaveLength(2));
    expect(JSON.stringify([demo.results, demo.audit])).not.toMatch(/Private diagnostic|bogus/u);
  } finally {
    await demo.close();
  }
});

it("isolates an offline environment and namespaces ids even when two aliases reach the same T3 server", async () => {
  const demo = await fixture();
  const controller = new AbortController();
  const failing = new T3Adapter({ id: "offline", name: "Offline", url: "http://127.0.0.1:1", token: async () => READ });
  const address = demo.t3.address();
  if (!address || typeof address === "string") throw new Error("No test T3 address");
  const alias = new T3Adapter({
    id: "alias", name: "Alias", url: `http://127.0.0.1:${address.port}`, token: async () => READ,
  });
  const adapters = [failing, alias].map((adapter) => adapter.run((event) => demo.state.apply(adapter.id, event), controller.signal));
  try {
    await vi.waitFor(() => expect(demo.state.current.envs).toEqual(expect.arrayContaining([
      expect.objectContaining({ id: "offline", online: false }),
      expect.objectContaining({ id: "local", online: true }),
      expect.objectContaining({ id: "alias", online: true }),
    ])));
    const tasks = demo.state.current.tasks;
    expect(tasks.map(({ env }) => env).sort()).toEqual(["alias", "local"]);
    expect(new Set(tasks.map(({ id }) => id)).size).toBe(2);
    expect(new Set(tasks.map(({ request }) => request?.id)).size).toBe(2);
  } finally {
    controller.abort();
    await Promise.all(adapters);
    await demo.close();
  }
});

it("revokes an old offer when the same upstream request changes context", async () => {
  const demo = await fixture();
  try {
    await vi.waitFor(() => expect(demo.current()?.request?.offer).toBeDefined());
    const old = demo.current()!;
    demo.changeApproval("npm run build");
    await vi.waitFor(() => expect(demo.current()?.request).toMatchObject({
      id: old.request?.id, summary: "Run: npm run build", detail: "npm run build",
      offer: expect.stringMatching(/^[a-f0-9]{32}$/u),
    }));
    expect(demo.current()?.request?.offer).not.toBe(old.request?.offer);
    demo.respond(old, "accept");
    await vi.waitFor(() => expect(demo.results[0]).toMatchObject({ ok: false, error: "expired" }));
    expect(demo.calls.filter(({ tag }) => tag === "orchestration.dispatchCommand")).toHaveLength(0);
    demo.respond(demo.current()!, "decline");
    await vi.waitFor(() => expect(demo.results[1]).toMatchObject({ ok: true }));
  } finally {
    await demo.close();
  }
});

it("redacts sensitive scope before projection and leaves incomplete context read-only", async () => {
  const demo = await fixture();
  try {
    await vi.waitFor(() => expect(demo.current()?.request?.offer).toBeDefined());
    const old = demo.current()!;
    const raw = 'check "/home/sample person/report" https://example:sample-secret@example.test/repo ' +
      'someone@example.test TOKEN="example-value"';
    demo.changeApproval(raw);
    await vi.waitFor(() => expect(demo.current()?.request?.detail).toBe(
      'check "[redacted-path]" [redacted-url] [redacted-email] TOKEN=[redacted]',
    ));
    const request = demo.current()?.request;
    expect(JSON.stringify(request)).not.toMatch(/sample person|report|sample-secret|someone@example|example-value/u);
    expect(request?.offer).toBeUndefined();
    expect(request?.options).toBeUndefined();
    demo.changeApproval(`inspect ${"catalogue/".repeat(40)}detail`);
    await vi.waitFor(() => expect(demo.current()?.request?.detail?.endsWith("…")).toBe(true));
    expect(demo.current()?.request?.offer).toBeUndefined();
    demo.changeApproval();
    await vi.waitFor(() => expect(demo.current()?.request?.detail).toBeUndefined());
    demo.respond(old, "accept");
    await vi.waitFor(() => expect(demo.results[0]).toMatchObject({ ok: false, error: "expired" }));
    expect(demo.notices).toEqual([]);
  } finally {
    await demo.close();
  }
});

it("keeps unavailable voice models from creating failed threads or switching models", async () => {
  const demo = await fixture({ voice: "Start the project tests.", models: ["other-model"] });
  try {
    await vi.waitFor(() => expect(demo.canAct()).toBe(true));
    demo.voiceRequest("v_missing", "new", demo.current()!.id);
    await vi.waitFor(() => expect(demo.voiceFrames[0]?.t).toBe("voice.transcript"));
    const offer = demo.voiceFrames[0];
    if (offer?.t !== "voice.transcript") throw new Error("Missing offer");
    demo.voiceConfirm("v_missing", "start", offer.projects![0]!.id);
    await vi.waitFor(() => expect(demo.voiceFrames[1]).toMatchObject({
      t: "voice.result", ok: false, error: "Model unavailable. Change the T3 default.",
    }));
    expect(demo.calls.some(call => call.tag === "orchestration.launchThread")).toBe(false);
  } finally { await demo.close(); }
});

const muse = "meta/muse-spark-1.3-contributor";
it.each([
  { model: muse, available: false, fallback: true, ready: true, expected: "codex" },
  { model: muse, available: true, fallback: true, ready: true, expected: "opencode" },
  { model: muse, available: false, fallback: false, ready: true, expected: undefined },
  { model: muse, available: false, fallback: true, ready: false, expected: undefined },
  { model: "another-model", available: false, fallback: true, ready: true, expected: undefined },
])("routes a confirmed voice launch with %o", async ({ model, available, fallback, ready, expected }) => {
  const demo = await fixture({ voice: "Start the project tests.", launchModel: model, fallback,
    models: [available ? model : "replacement"], codexReady: ready });
  try {
    await vi.waitFor(() => expect(demo.canAct()).toBe(true));
    demo.voiceRequest("v_new", "new", demo.current()!.id);
    await vi.waitFor(() => expect(demo.voiceFrames[0]?.t).toBe("voice.transcript"));
    const offer = demo.voiceFrames[0];
    if (offer?.t !== "voice.transcript") throw new Error("Missing offer");
    demo.voiceConfirm("v_new", "start", offer.projects![0]!.id);
    await vi.waitFor(() => expect(demo.voiceFrames[1]).toMatchObject({ t: "voice.result", ok: !!expected }));
    const launches = demo.calls.filter(call => call.tag === "orchestration.launchThread");
    expect(launches).toHaveLength(expected ? 1 : 0);
    if (expected) {
      expect(record(launches[0]?.payload).modelSelection).toEqual(expected === "codex"
        ? { instanceId: "codex", model: "preferred" }
        : { instanceId: "opencode", model, options: { example: true } });
    }
  } finally { await demo.close(); }
});
