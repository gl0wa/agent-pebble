import { truncate } from "../core/limits.js";
import { nowSeconds, string, VOICE_INTENTS } from "../core/protocol.js";
import type { Quota, Task, VoiceCapabilities, VoiceFrame, VoiceIntent, VoiceMode, VoiceProject } from "../core/protocol.js";
import { AUDIO_FRAME_BYTES, RECORDING_BYTES, RECORDING_MS, streamSpeech } from "./audio.js";
import type { SpeechToText, TextToSpeech } from "./audio.js";
import { resolveIntent, statusReply } from "./intent.js";

const ID = /^[a-zA-Z0-9_-]{1,24}$/u;
const IDLE_MS = 5000;
const CONFIRM_MS = 60_000;
const DEVICE_REPLY_MS = 14_000;
const MAX_SESSION_IDS = 4096;
const TEXT_BYTES = 280;
const ACTIONS = {
  reply: { id: "send", label: "Send" },
  answer: { id: "answer", label: "Answer" },
  new: { id: "start", label: "Start" },
} as const;

export type VoiceAction =
  | { intent: "reply"; task: string }
  | { intent: "answer"; task: string; question: string }
  | { intent: "new"; task?: string; project: string };

export interface VoiceBackend {
  task(id: string): Task | undefined;
  prepareTask?(task: string, signal: AbortSignal): Promise<boolean>;
  question(task: string): string | undefined;
  canAct(task: string): boolean;
  projects(task?: string): VoiceProject[];
  status(): { tasks: readonly Task[]; quotas: readonly Quota[] };
  dispatch(action: VoiceAction, text: string, canSend: () => boolean, signal: AbortSignal): Promise<{ text: string } | { error: string }>;
}

export interface VoicePeer {
  device: string;
  authenticated(): boolean;
  canMutate(): boolean;
  canPlay(): boolean;
  send(frame: VoiceFrame | Buffer): boolean;
}

interface Session {
  id: string;
  peer: VoicePeer;
  mode: VoiceMode;
  task?: Pick<Task, "id" | "env" | "project" | "title">;
  phase: "recording" | "transcribing" | "confirming" | "dispatching" | "playing";
  controller: AbortController;
  pcm?: Buffer;
  bytes: number;
  idle?: NodeJS.Timeout;
  deadline?: NodeJS.Timeout;
  offer?: { text: string; intent: Exclude<VoiceIntent, "status">; question?: string; projects?: VoiceProject[] };
}

export class VoiceSessions {
  private readonly sessions = new Map<string, Session>();
  private readonly usedIds = new WeakMap<VoicePeer, Set<string>>();
  private engine?: SpeechToText;
  private transcribing = false;

  constructor(
    private readonly backend: VoiceBackend,
    private readonly speech: TextToSpeech,
    private readonly audit: (message: string) => void,
  ) {}

  configure(engine?: SpeechToText): void {
    if (this.engine === engine) return;
    this.engine = engine;
    for (const session of this.sessions.values()) this.drop(session);
  }

  capabilities(canMutate: boolean): VoiceCapabilities | undefined {
    if (this.engine?.available()) {
      return { stt: true, tts: this.speech.available(), actions: canMutate ? VOICE_INTENTS : ["status"] };
    }
  }

  receive(peer: VoicePeer, frame: Record<string, unknown>): void {
    const id = string(frame.id);
    if (!ID.test(id)) return;
    if (frame.t === "voice.start") {
      if (!peer.authenticated()) return;
      const mode = VOICE_INTENTS.find((mode) => mode === frame.mode) ?? (frame.mode === "auto" ? "auto" : undefined);
      if (!mode) return;
      if (!this.engine?.available()) {
        peer.send({ t: "voice.result", id, ok: false, error: "voice unavailable" });
        return;
      }
      const existing = this.sessions.get(peer.device);
      if (existing?.phase === "playing" && existing.peer === peer && existing.id !== id) {
        this.drop(existing);
      } else if (existing) {
        if (existing.id !== id || existing.peer !== peer) peer.send({ t: "voice.result", id, ok: false, error: "voice busy" });
        return;
      }
      const used = this.usedIds.get(peer) ?? new Set<string>();
      if (used.has(id) || used.size >= MAX_SESSION_IDS) {
        peer.send({ t: "voice.result", id, ok: false, error: "start a new recording after reconnecting" });
        return;
      }
      this.usedIds.set(peer, used.add(id));
      const taskId = string(frame.task);
      const task = ID.test(taskId) ? this.backend.task(taskId) : undefined;
      if (frame.task !== undefined && !task) {
        peer.send({ t: "voice.result", id, ok: false, error: "task unavailable" });
        return;
      }
      const session: Session = {
        id, peer, mode, task: task && { id: task.id, env: task.env, project: task.project, title: task.title },
        phase: "recording", bytes: 0, controller: new AbortController(),
      };
      this.sessions.set(peer.device, session);
      this.resetIdle(session);
      session.deadline = setTimeout(() => void this.end(session), RECORDING_MS);
      if (session.task && (mode === "auto" || mode === "answer")) {
        void this.backend.prepareTask?.(session.task.id, session.controller.signal).catch(() => {});
      }
      return;
    }

    const session = this.sessions.get(peer.device);
    if (session?.peer !== peer || session.id !== id) return;
    if (frame.t === "voice.cancel") this.drop(session);
    else if (frame.t === "voice.end") void this.end(session);
    else if (frame.t === "voice.confirm") void this.confirm(session, frame);
  }

  audio(peer: VoicePeer, data: Buffer): void {
    const session = this.sessions.get(peer.device);
    if (session?.peer !== peer || session.phase !== "recording" || !data.length) return;
    if (data.length > AUDIO_FRAME_BYTES || data.length % 2) {
      this.fail(session, "invalid audio frame");
      return;
    }
    if (session.bytes + data.length > RECORDING_BYTES) {
      this.fail(session, "recording limit exceeded");
      return;
    }
    const next = session.bytes + data.length;
    if (!session.pcm || session.pcm.length < next) {
      const grown = Buffer.allocUnsafe(Math.min(RECORDING_BYTES, Math.max(next, 32768, (session.pcm?.length ?? 0) * 2)));
      session.pcm?.copy(grown, 0, 0, session.bytes);
      session.pcm = grown;
    }
    data.copy(session.pcm, session.bytes);
    session.bytes += data.length;
    this.resetIdle(session);
  }

  disconnect(peer: VoicePeer): void {
    const session = this.sessions.get(peer.device);
    if (session?.peer === peer) this.drop(session);
  }

  private resetIdle(session: Session): void {
    if (session.idle) session.idle.refresh();
    else session.idle = setTimeout(() => this.fail(session, "recording timed out"), IDLE_MS);
  }

  private drop(session: Session): void {
    if (this.sessions.get(session.peer.device) === session) this.sessions.delete(session.peer.device);
    clearTimeout(session.deadline);
    clearTimeout(session.idle);
    session.pcm = undefined;
    session.offer = undefined;
    session.controller.abort();
  }

  private fail(session: Session, error: string): void {
    if (session.controller.signal.aborted) return;
    session.peer.send({ t: "voice.result", id: session.id, ok: false, error });
    this.drop(session);
  }

  private async end(session: Session): Promise<void> {
    if (session.phase !== "recording") return;
    if (!session.peer.authenticated()) return this.drop(session);
    const engine = this.engine;
    if (!engine) return this.fail(session, "voice unavailable");
    if (!session.pcm) return this.fail(session, "no audio received");
    if (this.transcribing) return this.fail(session, "speech recognizer busy");
    clearTimeout(session.deadline);
    clearTimeout(session.idle);
    session.phase = "transcribing";
    session.deadline = setTimeout(() => this.fail(session, "transcription timed out"), DEVICE_REPLY_MS);
    const pcm = session.pcm.subarray(0, session.bytes);
    session.pcm = undefined;
    const signal = session.controller.signal;
    let text: string;
    this.transcribing = true;
    try {
      text = truncate((await engine.transcribe(pcm, signal)).trim(), TEXT_BYTES).trim();
    } catch {
      return this.fail(session, "transcription failed");
    } finally {
      this.transcribing = false;
    }
    if (signal.aborted || !session.peer.authenticated()) return this.drop(session);
    if (!text) return this.fail(session, "no speech recognized");

    const task = session.task;
    const detailsReady = task && (session.mode === "auto" || session.mode === "answer") && this.backend.prepareTask
      ? await this.backend.prepareTask(task.id, signal).catch(() => false) : true;
    if (signal.aborted || !session.peer.authenticated()) return this.drop(session);
    clearTimeout(session.deadline);
    const liveTask = this.currentTarget(session);
    const question = liveTask && this.backend.question(liveTask.id);
    const intent = resolveIntent(session.mode, text, Boolean(task), Boolean(question));
    const canMutate = intent !== "status" && session.peer.canMutate();
    const projects = intent === "new" && canMutate
      ? this.backend.projects(liveTask?.id).slice(0, 6).map(({ id, name }) => ({ id, name })) : undefined;
    const available = canMutate && (intent === "new" ? Boolean(projects?.length)
      : Boolean(detailsReady && liveTask && this.backend.canAct(liveTask.id) && (intent !== "answer" || question)));
    const actions = intent !== "status" && available ? [ACTIONS[intent]] : [];
    if (!session.peer.send({
      t: "voice.transcript", id: session.id, text, intent, actions, projects,
      target: task && { task: task.id, title: task.title },
    })) return this.drop(session);

    if (intent === "status") {
      const reply = truncate(statusReply(text, this.backend.status()), TEXT_BYTES);
      session.phase = "playing";
      try {
        if (session.peer.send({ t: "voice.reply", id: session.id, text: reply }) &&
            session.peer.canPlay() && this.speech.available()) {
          const audio = await this.speech.synthesize(reply, signal);
          if (session.peer.canPlay()) await streamSpeech(audio, session.peer.send, signal);
        }
      } catch {
        // The written reply remains available if speech synthesis or playback fails.
      } finally {
        this.drop(session);
      }
    } else if (!available) {
      this.fail(session, !canMutate ? "voice grant required" : !detailsReady ? "question details unavailable"
        : intent === "new" ? "no writable project available" : intent === "answer" && !question
        ? "no pending free-text question" : "task unavailable for voice actions");
    } else {
      session.phase = "confirming";
      session.offer = { text, intent, question, projects };
      session.deadline = setTimeout(() => this.fail(session, "confirmation expired"), CONFIRM_MS);
    }
  }

  private currentTarget({ task }: Session): Task | undefined {
    if (!task) return;
    const current = this.backend.task(task.id);
    if (current && current.env === task.env && current.project === task.project && current.title === task.title) return current;
  }

  private async confirm(session: Session, frame: Record<string, unknown>): Promise<void> {
    const offer = session.offer;
    if (session.phase !== "confirming" || !offer || !session.peer.authenticated()) return;
    if (!session.peer.canMutate()) return this.fail(session, "voice grant required");
    if (frame.action !== ACTIONS[offer.intent].id) return this.fail(session, "invalid action");
    const task = session.task?.id;
    let action: VoiceAction;
    if (offer.intent === "new") {
      const project = offer.projects?.find(({ id }) => id === frame.project);
      if (!project) return this.fail(session, "invalid project");
      action = { intent: "new", task, project: project.id };
    } else {
      if (!task) return this.fail(session, "task unavailable");
      if (offer.intent === "answer") {
        const question = offer.question;
        if (!question) return this.fail(session, "question expired");
        action = { intent: "answer", task, question };
      } else {
        action = { intent: "reply", task };
      }
    }
    session.phase = "dispatching";
    session.offer = undefined;
    clearTimeout(session.deadline);
    session.deadline = setTimeout(() => this.fail(session, "dispatch timed out"), DEVICE_REPLY_MS);
    const signal = session.controller.signal;
    const canSend = () => !signal.aborted && session.peer.authenticated() && session.peer.canMutate() &&
      (action.intent === "new" || (Boolean(this.currentTarget(session)) && this.backend.canAct(action.task))) &&
      (action.intent !== "answer" || this.backend.question(action.task) === action.question);
    let result: { text: string } | { error: string };
    try {
      if (action.intent !== "new" && (!this.currentTarget(session) || !this.backend.canAct(action.task))) {
        result = { error: "task unavailable" };
      } else if (action.intent === "answer" && this.backend.question(action.task) !== action.question) {
        result = { error: "question expired" };
      } else {
        result = await this.backend.dispatch(action, offer.text, canSend, signal);
      }
    } catch {
      result = { error: "dispatch failed" };
    }
    this.audit(JSON.stringify({
      t: "voice.audit", at: nowSeconds(), task: task ?? null, action: action.intent,
      outcome: "error" in result ? result.error : "ok",
    }));
    if ("error" in result) this.fail(session, result.error);
    else if (!signal.aborted) {
      session.peer.send({ t: "voice.result", id: session.id, ok: true, text: truncate(result.text, TEXT_BYTES) });
      this.drop(session);
    }
  }
}
