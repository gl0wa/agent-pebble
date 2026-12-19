import { expect, it, vi } from "vitest";
import { HomeAssistant, routeHome, validateHomeConfig, type HomeConfig } from "../src/voice/home.js";
import { lookupContext, type ContextSource } from "../src/voice/lookup.js";
import { parseTurn } from "../src/voice/companion.js";
import { VoiceSessions, type VoiceBackend, type VoicePeer } from "../src/voice/session.js";
import type { VoiceFrame } from "../src/core/protocol.js";

const config: HomeConfig = { enabled: true, allowVoiceMutations: false, url: "https://home.example.test", tokenFile: "/private/example-token",
  lights: [{ id: "light.demo_a", aliases: ["desk lamp", "shared lamp"] }, { id: "light.demo_b", aliases: ["wall light", "shared lamp"] }] };
const signal = () => new AbortController().signal;

it("validates only HTTPS origins, private token paths and light allowlists", () => {
  expect(validateHomeConfig(config)).toEqual(config);
  for (const url of ["http://home.example.test", "https://user:pass@home.example.test", "https://home.example.test/path", "https://home.example.test/?token=x"]) {
    expect(() => validateHomeConfig({ ...config, url })).toThrow();
  }
  expect(() => validateHomeConfig({ ...config, lights: [{ id: "switch.demo", aliases: ["desk"] }] })).toThrow();
});

it("routes only absolute commands and asks for ambiguous or unknown targets", () => {
  expect(routeHome("turn the desk lamp on", config)).toEqual({ proposal: { target: "light.demo_a", action: "on" } });
  expect(routeHome("set desk lamp to 40 percent", config)).toEqual({ proposal: { target: "light.demo_a", action: "on", brightness: 40 } });
  expect(routeHome("is the desk lamp on?", config)).toEqual({ proposal: { target: "light.demo_a", action: "state" } });
  for (const text of ["turn shared lamp on", "turn unknown light on", "turn desk lamp on and wall light off", "do not turn desk lamp on", "set desk lamp to 101 percent", "make desk lamp brighter"]) {
    expect(routeHome(text, config)).toHaveProperty("reply");
  }
  expect(routeHome("tell it to run tests", config)).toBeUndefined();
  expect(routeHome("tell it to fix the desk lamp UI", config)).toBeUndefined();
});

it("separately requires enabling and the live device grant, including at dispatch", async () => {
  let c = config;
  const request = vi.fn<typeof fetch>().mockResolvedValue(new Response("[]"));
  let grant = true;
  const home = new HomeAssistant(() => c, request, () => { grant = false; return "invented-token"; });
  const proposal = { target: "light.demo_a", action: "on" as const };
  expect(await home.execute(proposal, () => true, signal())).toContain("disabled");
  c = { ...config, allowVoiceMutations: true };
  expect(await home.execute(proposal, () => false, signal())).toContain("grant");
  expect(await home.execute(proposal, () => grant, signal())).toContain("before dispatch");
  expect(request).not.toHaveBeenCalled();
});

it("reads validated state without granting mutations and never follows a redirect", async () => {
  const request = vi.fn<typeof fetch>().mockResolvedValue(new Response(JSON.stringify({ entity_id: "light.demo_a", state: "on", attributes: { brightness: 128 } })));
  const home = new HomeAssistant(() => config, request, () => "invented-token");
  expect(await home.execute({ target: "light.demo_a", action: "state" }, () => false, signal())).toContain("50 percent");
  expect(request.mock.calls[0]![1]).toMatchObject({ method: "GET", redirect: "error" });
  request.mockResolvedValue(new Response(JSON.stringify({ entity_id: "light.other", state: "on" })));
  expect(await home.execute({ target: "light.demo_a", action: "state" }, () => false, signal())).toContain("unavailable");
});

it("validates proposals, sends one fixed service request and reports uncertain mutations without retry", async () => {
  const request = vi.fn<typeof fetch>().mockRejectedValue(new Error("connection lost"));
  const home = new HomeAssistant(() => ({ ...config, allowVoiceMutations: true }), request, () => "invented-token");
  expect(await home.execute({ target: "light.other", action: "on" }, () => true, signal())).toContain("Invalid");
  expect(await home.execute({ target: "light.demo_a", action: "on", brightness: NaN }, () => true, signal())).toContain("Invalid");
  expect(request).not.toHaveBeenCalled();
  expect(await home.execute({ target: "light.demo_a", action: "on", brightness: 42 }, () => true, signal())).toContain("outcome is unknown");
  expect(request).toHaveBeenCalledTimes(1);
  expect(String(request.mock.calls[0]![0])).toBe("https://home.example.test/api/services/light/turn_on");
  expect(JSON.parse(String(request.mock.calls[0]![1]?.body))).toEqual({ entity_id: "light.demo_a", brightness_pct: 42 });
});

it("cancels before dispatch and bounds in-flight requests", async () => {
  vi.useFakeTimers();
  try {
    const request = vi.fn<typeof fetch>().mockImplementation(async (_url, init) => new Promise((_resolve, reject) => {
      init?.signal?.addEventListener("abort", () => reject(new Error("cancelled")), { once: true });
    }));
    const home = new HomeAssistant(() => ({ ...config, allowVoiceMutations: true }), request, () => "invented-token");
    const cancelled = new AbortController(); cancelled.abort();
    expect(await home.execute({ target: "light.demo_a", action: "on" }, () => true, cancelled.signal)).toContain("before dispatch");
    expect(request).not.toHaveBeenCalled();
    const controller = new AbortController();
    const result = home.execute({ target: "light.demo_a", action: "on" }, () => true, controller.signal);
    controller.abort();
    expect(await result).toContain("unknown");
    expect(request).toHaveBeenCalledTimes(1);
    const timeout = home.execute({ target: "light.demo_a", action: "on" }, () => true, signal());
    await vi.advanceTimersByTimeAsync(4001);
    expect(await timeout).toContain("unknown");
    expect(request).toHaveBeenCalledTimes(2);
  } finally { vi.useRealTimers(); }
});

function source(env: string, count = 1): ContextSource {
  return { contextCatalog: () => Array.from({ length: count }, (_, n) => ({ id: `${env}_${n}`, env, projectId: "p_demo", project: "Workshop", title: `Task ${n}` })),
    voiceContext: vi.fn(async () => "[assistant] Tests passed; device not verified.") };
}
it("disambiguates projects across environments before reading any thread", async () => {
  const local = source("local"), remote = source("remote");
  expect((await lookupContext([local, remote], { text: "How is Workshop?" }, signal())).kind).toBe("ambiguous");
  expect(local.voiceContext).not.toHaveBeenCalled(); expect(remote.voiceContext).not.toHaveBeenCalled();
  const result = await lookupContext([local, remote], { text: "How is remote Workshop?" }, signal());
  expect(result.text).toContain("Tests passed"); expect(result.text).toContain("not full conversation history");
  expect(local.voiceContext).not.toHaveBeenCalled(); expect(remote.voiceContext).toHaveBeenCalledTimes(1);
});
it("bounds context fanout and cancels all temporary subscriptions", async () => {
  const s = source("remote", 10);
  const result = await lookupContext([s], { text: "Workshop" }, signal());
  expect(result.text).toContain("Additional matches omitted");
  expect(s.voiceContext).toHaveBeenCalledTimes(3);
  for (const call of vi.mocked(s.voiceContext).mock.calls) expect(call[1].aborted).toBe(true);
});
it("times out an unresponsive context source", async () => {
  vi.useFakeTimers();
  try {
    const s = source("local"); s.voiceContext = async () => new Promise(() => {});
    const pending = lookupContext([s], { text: "Workshop" }, signal());
    await vi.advanceTimersByTimeAsync(2100);
    expect((await pending).text).toContain("unavailable");
  } finally { vi.useRealTimers(); }
});
it("rejects malformed or oversized structured companion drafts without clipping", () => {
  expect(parseTurn("plain response", "chat")).toBeUndefined();
  expect(parseTurn(JSON.stringify({ mode: "chat", say: "Ready", draft: { kind: "send", text: "x".repeat(271) } }), "chat")).toBeUndefined();
  expect(parseTurn(JSON.stringify({ mode: "chat", say: "Ready", draft: { kind: "arbitrary", text: "x" } }), "chat")).toBeUndefined();
  expect(parseTurn(JSON.stringify({ mode: "chat", say: "Hello", draft: null }), "chat")).toEqual({ mode: "chat", say: "Hello", draft: undefined });
});

it("routes home before focused T3 replies and rejects clipped utterances before dispatch", async () => {
  const frames: (VoiceFrame | Buffer)[] = [];
  const task = { id: "t_demo", env: "local", project: "Workshop", title: "Task", phase: "running" as const, provider: "codex", model: "demo" };
  const backend: VoiceBackend = { task: () => task, question: () => undefined, canAct: () => true, projects: () => [], status: () => ({ tasks: [task], quotas: [] }), dispatch: vi.fn(async () => ({ text: "sent" })) };
  const request = vi.fn<typeof fetch>().mockResolvedValue(new Response("[]"));
  const home = new HomeAssistant(() => ({ ...config, allowVoiceMutations: true }), request, () => "invented-token");
  const companion = { enabled: () => true, turn: vi.fn(async () => ({ mode: "chat" as const, say: "The task is running." })) };
  const voice = new VoiceSessions(backend, { available: () => false, synthesize: async () => Buffer.alloc(0) }, () => {}, undefined, companion, home);
  let text = "turn desk lamp on";
  voice.configure({ available: () => true, transcribe: async () => text });
  const peer: VoicePeer = { device: "demo", authenticated: () => true, canMutate: () => true, canPlay: () => false, send: f => Boolean(frames.push(f)) };
  const record = (id: string) => { voice.receive(peer, { t: "voice.start", id, mode: "auto", task: task.id }); voice.audio(peer, Buffer.alloc(8)); voice.receive(peer, { t: "voice.end", id }); };
  record("v_one"); await vi.waitFor(() => expect(frames).toContainEqual(expect.objectContaining({ t: "voice.reply" })));
  expect(request).toHaveBeenCalledTimes(1); expect(backend.dispatch).not.toHaveBeenCalled();
  expect(frames).toContainEqual(expect.objectContaining({ t: "voice.transcript", actions: [], intent: "status" }));
  text = `turn desk lamp on ${" ".repeat(280)} but don't do it yet`;
  record("v_two"); await vi.waitFor(() => expect(frames).toContainEqual(expect.objectContaining({ t: "voice.result", error: "transcript too long" })));
  expect(request).toHaveBeenCalledTimes(1);
  expect(companion.turn).not.toHaveBeenCalled();
  text = "How is it doing?";
  record("v_three"); await vi.waitFor(() => expect(companion.turn).toHaveBeenCalledTimes(1));
  expect(companion.turn).toHaveBeenCalledWith(expect.objectContaining({ task: expect.objectContaining({ id: task.id }) }));
  voice.disconnect(peer);
});


it("resolves configured environment display names instead of requiring opaque IDs", async () => {
  const local = source("source_a"), remote = source("source_b");
  const catalog = remote.contextCatalog();
  remote.contextCatalog = () => catalog.map(entry => ({ ...entry, environmentName: "Remote workshop" }));
  const result = await lookupContext([local, remote], { text: "How is Workshop on Remote workshop?" }, signal());
  expect(result.kind).toBe("context");
  expect(local.voiceContext).not.toHaveBeenCalled();
  expect(remote.voiceContext).toHaveBeenCalledTimes(1);
});

it("never offers a cross-project lookup draft against the focused task", async () => {
  const frames: (VoiceFrame | Buffer)[] = [];
  const task = { id: "t_focus", env: "local", project: "Focus", title: "Task", phase: "running" as const, provider: "codex", model: "demo" };
  const backend: VoiceBackend = { task: () => task, question: () => undefined, canAct: () => true, projects: () => [],
    lookup: async () => ({ kind: "context", text: "Other project information" }),
    status: () => ({ tasks: [task], quotas: [] }), dispatch: vi.fn(async () => ({ text: "sent" })) };
  const companion = { enabled: () => true, turn: vi.fn(async () => ({ mode: "chat" as const, say: "Open the intended task first.", draft: { kind: "send" as const, text: "Rerun the tests" } })) };
  const voice = new VoiceSessions(backend, { available: () => false, synthesize: async () => Buffer.alloc(0) }, () => {}, undefined, companion);
  voice.configure({ available: () => true, transcribe: async () => "Tell Workshop to rerun tests" });
  const peer: VoicePeer = { device: "demo", authenticated: () => true, canMutate: () => true, canPlay: () => false, send: f => Boolean(frames.push(f)) };
  voice.receive(peer, { t: "voice.start", id: "v_lookup", mode: "auto", task: task.id });
  voice.audio(peer, Buffer.alloc(8)); voice.receive(peer, { t: "voice.end", id: "v_lookup" });
  await vi.waitFor(() => expect(frames).toContainEqual(expect.objectContaining({ t: "voice.reply" })));
  expect(companion.turn).toHaveBeenCalledWith(expect.objectContaining({ allowed: [] }));
  expect(frames).toContainEqual(expect.objectContaining({ t: "voice.transcript", actions: [] }));
  expect(backend.dispatch).not.toHaveBeenCalled();
  voice.disconnect(peer);
});
