import { afterEach, expect, it, vi } from "vitest";
import { ThreadRequests } from "../src/adapters/t3/requests.js";
import { validateConfig } from "../src/core/config.js";
import type { Quota, Task, VoiceFrame, VoiceMode } from "../src/core/protocol.js";
import { AUDIO_FRAME_BYTES, PLAYBACK_BYTES, RECORDING_BYTES, streamSpeech } from "../src/voice/audio.js";
import { resolveIntent, statusReply } from "../src/voice/intent.js";
import { VoiceSessions } from "../src/voice/session.js";
import type { VoiceBackend, VoicePeer } from "../src/voice/session.js";

const task: Task = {
  id: "t_task", env: "local", project: "Workshop", title: "Arrange cones",
  phase: "waiting_input", provider: "claude", model: "Example",
};
const quota: Quota = {
  provider: "claude", label: "Claude", status: "stale", checked: 42,
  windows: [{ kind: "session", label: "five hours", used: 62 }, { kind: "weekly", label: "the week", used: 15 }],
};

function setup({ text = "Please use the blue cones.", available = true, tts = false, canPlay = true } = {}) {
  let liveTask: Task | undefined = task;
  let question: string | undefined = "q_question";
  let authenticated = true;
  let granted = true;
  const frames: (VoiceFrame | Buffer)[] = [];
  const audit = vi.fn();
  const dispatch = vi.fn<VoiceBackend["dispatch"]>().mockImplementation(async (_action, _text, canSend) =>
    canSend() ? { text: "Accepted." } : { error: "expired" });
  const transcribe = vi.fn<(pcm: Buffer, signal: AbortSignal) => Promise<string>>().mockResolvedValue(text);
  const synthesize = vi.fn().mockResolvedValue(Buffer.alloc(2));
  const voice = new VoiceSessions({
    task: (id) => id === liveTask?.id ? liveTask : undefined,
    question: () => question,
    canAct: () => true,
    projects: () => Array.from({ length: 8 }, (_, index) => ({ id: `p_${index}`, name: `Project ${index}` })),
    status: () => ({ tasks: [task], quotas: [quota] }),
    dispatch,
  }, { available: () => tts, synthesize }, audit);
  voice.configure({ available: () => available, transcribe });
  const peer: VoicePeer = {
    device: "pebble-a1b2", authenticated: () => authenticated, canMutate: () => granted,
    canPlay: () => canPlay, send: (frame) => Boolean(frames.push(frame)),
  };
  const offer = () => {
    const frame = frames.findLast((frame) => !Buffer.isBuffer(frame) && frame.t === "voice.transcript");
    return !Buffer.isBuffer(frame) && frame?.t === "voice.transcript" ? frame.offer : undefined;
  };
  let id = "";
  let nextId = 0;
  return {
    voice, peer, frames, transcribe, dispatch, synthesize, audit, offer,
    start: (mode: VoiceMode, focus: string | null = task.id, next?: string) => {
      nextId++;
      id = next ?? (nextId === 1 ? "v_test" : `v_test_${nextId}`);
      voice.receive(peer, { t: "voice.start", id, mode, task: focus ?? undefined });
    },
    end: () => voice.receive(peer, { t: "voice.end", id }),
    frame: (t: string, fields = {}) => voice.receive(peer, { t, id, offer: offer(), ...fields }),
    audio: (bytes = 8) => voice.audio(peer, Buffer.alloc(bytes)),
    removeTask: () => { liveTask = undefined; },
    expireQuestion: () => { question = undefined; },
    revoke: () => { authenticated = false; },
    revokeGrant: () => { granted = false; },
    renameTask: () => { liveTask = { ...task, title: "Different task title" }; },
  };
}

afterEach(() => vi.useRealTimers());

it.each<[VoiceMode, string, boolean, boolean, string]>([
  ["reply", "status please", true, true, "reply"],
  ["status", "start this", true, true, "status"],
  ["answer", "anything", false, false, "answer"],
  ["new", "what is running?", true, true, "new"],
  ["auto", "new task, sort the cones", true, true, "answer"],
  ["auto", "what needs me?", true, false, "reply"],
  ["auto", "  New task: sort the cones", false, false, "new"],
  ["auto", "START the test.", false, false, "new"],
  ["auto", "Starting the test.", false, false, "status"],
  ["auto", "New taskbar", false, false, "status"],
  ["auto", "What needs me?", false, false, "status"],
  ["auto", "How much quota is left?", false, false, "status"],
  ["auto", "Some words", false, false, "status"],
])("resolves %s with %j, focus %s and free text %s to %s", (mode, text, focus, freeText, intent) => {
  expect(resolveIntent(mode, text, focus, freeText)).toBe(intent);
});

it("builds deterministic answers from task and quota state", () => {
  const state = { tasks: [task, { ...task, id: "t_second", title: "Paint the cones", phase: "running" as const }], quotas: [quota] };
  expect(statusReply("What needs me?", state)).toBe("One task needs attention. Arrange cones.");
  expect(statusReply("What's running?", state)).toBe("One task is running. Paint the cones.");
  expect(statusReply("How much Claude quota is left?", state)).toBe(
    "Claude has 38 percent left for five hours, 85 percent left for the week. This data may be out of date.",
  );
  expect(statusReply("How much Codex quota is left?", state)).toBe("No matching quota data is available.");
  expect(statusReply("status", state)).toBe("One task needs attention and one task is running.");
});

it("validates opt-in settings and English model language", () => {
  expect(validateConfig({}).voice).toEqual({ enabled: false, model: "base.en", language: "en", speaker: "system", museFallback: "off" });
  expect(() => validateConfig({ voice: { museFallback: true } })).toThrow(/voice.museFallback/u);
  expect(validateConfig({ voice: { speaker: "af_heart" } }).voice.speaker).toBe("af_heart");
  expect(() => validateConfig({ voice: { speaker: "other" } })).toThrow(/voice.speaker/u);
  expect(validateConfig({ voice: { enabled: true, model: "base", language: "auto" } }).voice.enabled).toBe(true);
  expect(() => validateConfig({ voice: { model: "../recording" } })).toThrow(/voice.model/u);
  expect(() => validateConfig({ voice: { language: "nl" } })).toThrow(/voice.language/u);
  expect(setup({ available: false }).voice.capabilities(true)).toBeUndefined();
  expect(setup({ tts: false }).voice.capabilities(true)).toEqual({ stt: true, tts: false, actions: ["reply", "answer", "status", "new"] });
});

it("recognizes only a pending single free-text question with an answer capability", () => {
  const requests = new ThreadRequests();
  const question = { id: "description", question: "Which description?", options: [] };
  const ready = { id: "r_example", kind: "user_input", status: "pending", responseCapability: { type: "message" } };
  const turnItem = (questions: unknown[]) => ({ type: "user_input_request", requestId: ready.id, questions });
  const snapshot = (questions: unknown[], request: unknown = ready) => {
    requests.update([{ kind: "snapshot", projection: { runtimeRequests: [request], turnItems: [turnItem(questions)] } }]);
    return requests.freeText(ready.id);
  };
  expect(snapshot([question])).toMatchObject({ id: "description" });
  expect(snapshot([question], { ...ready, responseCapability: { type: "live" } })).toMatchObject({ id: "description" });
  expect(snapshot([question], { ...ready, responseCapability: { type: "not_resumable" } })).toBeUndefined();
  expect(snapshot([question], { ...ready, status: "expired" })).toBeUndefined();
  for (const questions of [
    [{ ...question, question: "" }],
    [question, { ...question, id: "shape" }], [{ ...question, multiSelect: true }], [{ ...question, allowCustomAnswer: false }],
    [{ ...question, options: [{ label: "Blue" }], allowCustomAnswer: true }],
  ]) expect(snapshot(questions)).toBeUndefined();
});

it("requires a transcript and the offered action, then consumes the confirmation once", async () => {
  vi.useFakeTimers();
  const demo = setup({ text: "Use the blue cones." });
  demo.start("auto");
  demo.frame("voice.confirm", { action: "answer" });
  expect(demo.dispatch).not.toHaveBeenCalled();
  demo.audio();
  demo.end();
  await vi.advanceTimersByTimeAsync(0);
  const transcript = demo.frames[0];
  expect(transcript).toMatchObject({
    t: "voice.transcript", intent: "answer", offer: expect.stringMatching(/^[a-f0-9]{32}$/u), target: { task: task.id, title: task.title }, actions: [{ id: "answer" }],
  });
  if (Buffer.isBuffer(transcript) || transcript?.t !== "voice.transcript") throw new Error("Expected transcript");
  expect(Buffer.byteLength(transcript.text)).toBeLessThanOrEqual(280);
  demo.frame("voice.confirm", { action: "answer", offer: undefined });
  expect(demo.dispatch).not.toHaveBeenCalled();
  expect(demo.frames.pop()).toMatchObject({ ok: false, error: "confirmation expired" });
  demo.frame("voice.confirm", { action: "answer" });
  demo.frame("voice.confirm", { action: "answer" });
  await vi.advanceTimersByTimeAsync(0);
  expect(demo.dispatch).toHaveBeenCalledExactlyOnceWith(
    { intent: "answer", task: task.id, question: "q_question" }, transcript.text, expect.any(Function), expect.any(AbortSignal),
  );
  expect(demo.frames[1]).toMatchObject({ t: "voice.result", ok: true });
  expect(JSON.parse(demo.audit.mock.calls[0]![0])).toEqual({
    t: "voice.audit", task: task.id, action: "answer", at: expect.any(Number), outcome: "ok",
  });
  expect(demo.audit.mock.calls[0]![0]).not.toContain(transcript.text);
});

it.each([
  { intent: "reply", action: "send", change: "removeTask", error: "task unavailable" },
  { intent: "reply", action: "send", change: "renameTask", error: "task unavailable" },
  { intent: "reply", action: "send", change: "revokeGrant", error: "voice grant required" },
  { intent: "answer", action: "answer", change: "expireQuestion", error: "question expired" },
] as const)("rejects a stale $intent offer", async ({ intent, action, change, error }) => {
  vi.useFakeTimers();
  const demo = setup();
  demo.start(intent);
  demo.audio();
  demo.end();
  await vi.advanceTimersByTimeAsync(0);
  demo[change]();
  demo.frame("voice.confirm", { action });
  expect(demo.dispatch).not.toHaveBeenCalled();
  expect(demo.frames.at(-1)).toMatchObject({ t: "voice.result", ok: false, error });
});

it("offers at most six projects and rejects a project the device was never shown", async () => {
  vi.useFakeTimers();
  const demo = setup({ text: "Start the tests." });
  demo.start("auto", null);
  demo.audio();
  demo.end();
  await vi.advanceTimersByTimeAsync(0);
  expect(demo.frames[0]).toMatchObject({
    t: "voice.transcript", intent: "new", actions: [{ id: "start" }],
    projects: Array.from({ length: 6 }, (_, index) => ({ id: `p_${index}` })),
  });
  demo.frame("voice.confirm", { action: "start", project: "p_6" });
  expect(demo.dispatch).not.toHaveBeenCalled();
  expect(demo.frames.at(-1)).toMatchObject({ t: "voice.result", ok: false, error: "invalid project" });
});

it("answers status immediately and streams binary after the text reply", async () => {
  const demo = setup({ text: "What needs me?", tts: true });
  demo.start("status");
  demo.audio();
  demo.end();
  await vi.waitFor(() => expect(demo.frames.at(-1)).toMatchObject({ t: "audio.end" }));
  expect(demo.frames).toEqual([
    expect.objectContaining({ t: "voice.transcript", intent: "status", actions: [] }),
    { t: "voice.reply", id: "v_test", text: "One task needs attention. Arrange cones." },
    { t: "audio.start", id: expect.any(String), rate: 16_000 },
    Buffer.alloc(2),
    { t: "audio.end", id: (demo.frames[2] as { id: string }).id },
  ]);
  expect(demo.synthesize).toHaveBeenCalledExactlyOnceWith("One task needs attention. Arrange cones.", expect.any(AbortSignal));
  expect(demo.dispatch).not.toHaveBeenCalled();
});

it("keeps status text-only while device playback is disabled", async () => {
  vi.useFakeTimers();
  const demo = setup({ text: "What needs me?", tts: true, canPlay: false });
  demo.start("auto", null);
  demo.audio(1280);
  demo.end();
  await vi.advanceTimersByTimeAsync(0);
  expect(demo.frames.map((frame) => Buffer.isBuffer(frame) ? "PCM" : frame.t)).toEqual(["voice.transcript", "voice.reply"]);
  expect(demo.synthesize).not.toHaveBeenCalled();
});

it("discards zero-frame recordings and protects reused IDs until the device reconnects", async () => {
  vi.useFakeTimers();
  const demo = setup();
  demo.start("reply", task.id, "v_1");
  demo.frame("voice.cancel");
  demo.frame("voice.confirm", { action: "send" });
  expect(demo.transcribe).not.toHaveBeenCalled();
  expect(demo.frames).toHaveLength(0);

  demo.start("reply", task.id, "v_1");
  expect(demo.frames.at(-1)).toMatchObject({ t: "voice.result", ok: false });
  const rebooted = { ...demo.peer };
  demo.voice.receive(rebooted, { t: "voice.start", mode: "reply", id: "v_1", task: task.id });
  demo.voice.audio(rebooted, Buffer.alloc(1280));
  demo.voice.receive(rebooted, { t: "voice.end", id: "v_1" });
  await vi.advanceTimersByTimeAsync(0);
  demo.frame("voice.confirm", { action: "send" });
  expect(demo.dispatch).not.toHaveBeenCalled();
  demo.voice.receive(rebooted, { t: "voice.confirm", id: "v_1", action: "send", offer: demo.offer() });
  await vi.advanceTimersByTimeAsync(0);
  expect(demo.dispatch).toHaveBeenCalledTimes(1);
});

it("aborts slow transcription before the device's 15-second timeout", async () => {
  vi.useFakeTimers();
  const demo = setup();
  demo.transcribe.mockImplementationOnce((_pcm, signal) => new Promise((_resolve, reject) => {
    signal.addEventListener("abort", () => reject(signal.reason), { once: true });
  }));
  demo.start("auto", null);
  demo.audio(1280);
  demo.end();
  await vi.advanceTimersByTimeAsync(14_000);
  expect(demo.transcribe.mock.calls[0]?.[1].aborted).toBe(true);
  expect(demo.frames).toEqual([{ t: "voice.result", id: "v_test", ok: false, error: "transcription timed out" }]);
});

it("binds audio and confirmation to the original socket and drops on cancellation or revocation", async () => {
  vi.useFakeTimers();
  const demo = setup();
  demo.start("reply");
  const other = { ...demo.peer, send: vi.fn().mockReturnValue(true) };
  demo.voice.receive(other, { t: "voice.start", id: "v_other", mode: "reply", task: task.id });
  expect(other.send).toHaveBeenCalledWith({ t: "voice.result", id: "v_other", ok: false, error: "voice busy" });
  demo.voice.audio(other, Buffer.alloc(8));
  demo.audio(2);
  demo.end();
  await vi.advanceTimersByTimeAsync(0);
  expect(demo.transcribe).toHaveBeenCalledWith(Buffer.alloc(2), expect.any(AbortSignal));
  demo.voice.receive(other, { t: "voice.confirm", id: "v_test", action: "send", offer: demo.offer() });
  demo.frame("voice.cancel");
  demo.frame("voice.confirm", { action: "send" });
  demo.start("reply");
  demo.audio();
  demo.revoke();
  demo.end();
  expect(demo.dispatch).not.toHaveBeenCalled();
  expect(demo.transcribe).toHaveBeenCalledTimes(1);
});

it("enforces the frame and recording byte limits", () => {
  vi.useFakeTimers();
  const demo = setup();
  for (const bytes of [AUDIO_FRAME_BYTES + 2, 3]) {
    demo.start("reply");
    demo.audio(bytes);
    expect(demo.frames.at(-1)).toMatchObject({ t: "voice.result", ok: false, error: "invalid audio frame" });
  }
  demo.start("reply");
  for (let left = RECORDING_BYTES; left > 0; left -= AUDIO_FRAME_BYTES) demo.audio(Math.min(left, AUDIO_FRAME_BYTES));
  demo.audio(2);
  expect(demo.frames.at(-1)).toMatchObject({ t: "voice.result", ok: false, error: "recording limit exceeded" });
  expect(demo.transcribe).not.toHaveBeenCalled();
});

it("aborts a pending recognizer on disconnect and limits concurrent model loads", async () => {
  vi.useFakeTimers();
  const demo = setup();
  demo.transcribe.mockImplementationOnce((_pcm, signal) => new Promise((_resolve, reject) => {
    signal.addEventListener("abort", () => reject(new Error("aborted")), { once: true });
  }));
  demo.start("status");
  demo.audio();
  demo.end();
  const other = { ...demo.peer, device: "pebble-other" };
  demo.voice.receive(other, { t: "voice.start", id: "v_other", mode: "status" });
  demo.voice.audio(other, Buffer.alloc(2));
  demo.voice.receive(other, { t: "voice.end", id: "v_other" });
  expect(demo.frames).toContainEqual({ t: "voice.result", id: "v_other", ok: false, error: "speech recognizer busy" });
  const signal = demo.transcribe.mock.calls[0]![1];
  demo.voice.disconnect(demo.peer);
  await vi.advanceTimersByTimeAsync(0);
  expect(signal.aborted).toBe(true);
  expect(demo.frames).toHaveLength(1);
  demo.start("status");
  demo.audio();
  demo.end();
  await vi.advanceTimersByTimeAsync(0);
  expect(demo.frames.at(-1)).toMatchObject({ t: "voice.reply" });
});

it("expires recordings after five idle seconds and caps active recordings at thirty seconds", async () => {
  vi.useFakeTimers();
  const demo = setup();
  demo.start("reply");
  await vi.advanceTimersByTimeAsync(4999);
  demo.audio();
  await vi.advanceTimersByTimeAsync(4999);
  expect(demo.frames).toHaveLength(0);
  await vi.advanceTimersByTimeAsync(1);
  expect(demo.frames[0]).toMatchObject({ t: "voice.result", error: "recording timed out" });
  demo.start("reply");
  for (let seconds = 0; seconds < 30; seconds += 4) {
    demo.audio();
    await vi.advanceTimersByTimeAsync(Math.min(4, 30 - seconds) * 1000);
  }
  expect(demo.transcribe).toHaveBeenCalledExactlyOnceWith(Buffer.alloc(64), expect.any(AbortSignal));
  expect(demo.frames.at(-1)).toMatchObject({ t: "voice.transcript" });
  await vi.advanceTimersByTimeAsync(120_000);
  demo.frame("voice.confirm", { action: "send" });
  expect(demo.frames.at(-1)).toMatchObject({ t: "voice.result", error: "confirmation expired" });
  expect(demo.dispatch).not.toHaveBeenCalled();
});

it("prefills 640 ms, recovers from timer jitter and ends immediately after the final frame", async () => {
  let elapsed = 0;
  const clock = vi.spyOn(performance, "now").mockImplementation(() => elapsed);
  const frames: (VoiceFrame | Buffer)[] = [];
  const wait = vi.fn(async (ms: number) => {
    expect(frames.length).toBeGreaterThanOrEqual(6);
    elapsed += ms + (elapsed === 0 ? 50 : 0);
  });
  await streamSpeech(Buffer.alloc(PLAYBACK_BYTES + 2), (frame) => Boolean(frames.push(frame)), new AbortController().signal, wait);
  const chunks = frames.filter(Buffer.isBuffer);
  expect(chunks.every((chunk) => chunk.length > 0 && chunk.length <= AUDIO_FRAME_BYTES)).toBe(true);
  expect(Buffer.concat(chunks)).toHaveLength(PLAYBACK_BYTES);
  clock.mockRestore();
  expect(wait.mock.calls.slice(0, 2)).toEqual([[128, expect.any(AbortSignal)], [78, expect.any(AbortSignal)]]);
  expect(elapsed).toBe(20_000 - 640);
  expect(frames[0]).toMatchObject({ t: "audio.start", rate: 16_000 });
  expect(frames.at(-1)).toEqual({ t: "audio.end", id: (frames[0] as { id: string }).id });
});

it("shows a clipped transcript without offering to dispatch it", async () => {
  vi.useFakeTimers();
  const demo = setup({ text: "🙂".repeat(150) });
  demo.start("reply");
  demo.audio();
  demo.end();
  await vi.advanceTimersByTimeAsync(0);
  expect(demo.frames[0]).toMatchObject({ t: "voice.transcript", actions: [], offer: undefined });
  expect(demo.frames[1]).toMatchObject({ t: "voice.result", ok: false, error: "transcript too long" });
  expect(demo.dispatch).not.toHaveBeenCalled();
});

it("cancels a buffered reply without sending a frame after cancellation", async () => {
  const controller = new AbortController();
  const frames: (VoiceFrame | Buffer)[] = [];
  await streamSpeech(Buffer.alloc(PLAYBACK_BYTES), frame => Boolean(frames.push(frame)), controller.signal,
    async () => controller.abort());
  expect(frames.filter(Buffer.isBuffer)).toHaveLength(5);
  expect(frames.at(-1)).toMatchObject({ t: "audio.end" });
});
