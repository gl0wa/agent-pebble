import type { HomeAssistant, HomeRoute } from "./home.js";
import type { ContextQuery, ContextResult } from "./lookup.js";
import { setTimeout as delay } from "node:timers/promises";
import { truncate } from "../core/limits.js";
import { redact } from "../core/redact.js";
import { Offers, OFFER_MS } from "../device/offers.js";
import { nowSeconds, string, VOICE_INTENTS } from "../core/protocol.js";
import type { Quota, Task, VoiceCapabilities, VoiceFrame, VoiceIntent, VoiceMode, VoiceProject } from "../core/protocol.js";
import { AUDIO_FRAME_BYTES, RECORDING_BYTES, RECORDING_MS, streamSpeech } from "./audio.js";
import type { SpeechToText, TextToSpeech } from "./audio.js";
import { resolveIntent, statusReply } from "./intent.js";
import { baseMode, type Companion, type DraftKind } from "./companion.js";

const ID = /^[a-zA-Z0-9_-]{1,24}$/u;
const IDLE_MS = 5000;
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

/** PoC companion: decide a pending approval by voice (needs the respond grant too). */
export interface VoiceRespond { task: string; request: string; option: string }

export interface VoiceBackend {
  task(id: string): Task | undefined;
  prepareTask?(task: string, signal: AbortSignal): Promise<boolean>;
  question(task: string): string | undefined;
  canAct(task: string): boolean;
  projects(task?: string): VoiceProject[];
  status(): { tasks: readonly Task[]; quotas: readonly Quota[] };
  dispatch(action: VoiceAction, text: string, canSend: () => boolean, signal: AbortSignal): Promise<{ text: string } | { error: string }>;
  lookup?(query: ContextQuery, signal: AbortSignal): Promise<ContextResult>;
  context?(task: string, signal: AbortSignal): Promise<string | undefined>;
  respond?(input: VoiceRespond, canSend: () => boolean): Promise<{ text: string } | { error: string }>;
}

export interface VoicePeer {
  device: string;
  authenticated(): boolean;
  canMutate(): boolean;
  canPlay(): boolean;
  canRespond?(): boolean;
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
  offers: Offers<VoiceOffer>;
  context?: Promise<string | undefined>;
}

interface VoiceOffer {
  text: string;
  intent: Exclude<VoiceIntent, "status"> | "respond";
  actionId: string;
  question?: string;
  projects?: VoiceProject[];
  request?: { id: string; option: string };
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
    private readonly notify: (message: string) => void = () => {},
    private readonly companion?: Pick<Companion, "enabled" | "turn">,
    private readonly home?: HomeAssistant,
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
        phase: "recording", bytes: 0, controller: new AbortController(), offers: new Offers(),
      };
      this.sessions.set(peer.device, session);
      this.resetIdle(session);
      session.deadline = setTimeout(() => void this.end(session), RECORDING_MS);
      if (session.task && (mode === "auto" || mode === "answer")) {
        void this.backend.prepareTask?.(session.task.id, session.controller.signal).catch(() => {});
      }
      if (session.task && mode === "auto" && this.companion?.enabled() && this.backend.context) {
        session.context = this.backend.context(session.task.id, session.controller.signal).catch(() => undefined);
        session.context.catch(() => {});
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
    session.offers.clear();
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
    let transcript: string;
    this.transcribing = true;
    try {
      transcript = (await engine.transcribe(pcm, signal)).trim();
    } catch {
      return this.fail(session, "transcription failed");
    } finally {
      this.transcribing = false;
    }
    if (signal.aborted || !session.peer.authenticated()) return this.drop(session);
    if (!transcript) return this.fail(session, "no speech recognized");
    // Never let a clipped utterance lose a negation or condition before any proposal or mutation.
    if (Buffer.byteLength(transcript) > TEXT_BYTES) return this.fail(session, "transcript too long");
    const text = transcript;
    if (session.mode === "auto") {
      const home = this.home?.route(text);
      if (home) return this.homeTurn(session, text, home);
    }

    // A direct Home status request is already answerable from live bridge state.
    // Keep follow-ups, mixed requests and focused conversations with the companion.
    const direct = !session.task && /^(?:status(?: update)?|what(?:'s| is) (?:running|active|waiting)|what needs (?:me|my attention)|anything (?:need me|waiting)|how many (?:tasks|agents) are running|how much (?:(?:claude|codex|muse) )?quota (?:is left|do i have left))[?.!]*$/iu.test(text);
    if (session.mode === "auto" && !direct && this.companion?.enabled()) return this.converse(session, text);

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
    const truncated = Buffer.byteLength(transcript) > TEXT_BYTES;
    const available = canMutate && !truncated && (intent === "new" ? Boolean(projects?.length)
      : Boolean(detailsReady && liveTask && this.backend.canAct(liveTask.id) && (intent !== "answer" || question)));
    const offer = intent !== "status" && available
      ? session.offers.issue(session.id, { text, intent, actionId: ACTIONS[intent].id, question, projects }) : undefined;
    const actions = offer && intent !== "status" ? [ACTIONS[intent]] : [];
    if (!session.peer.send({
      t: "voice.transcript", id: session.id, text, intent, actions, offer: offer?.token,
      projects: offer?.snapshot.projects?.map(({ id, name }) => ({ id, name: redact(name) })),
      target: task && { task: task.id, title: redact(task.title) },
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
    } else if (!offer) {
      this.fail(session, !canMutate ? "voice grant required" : truncated ? "transcript too long" : !detailsReady ? "question details unavailable"
        : intent === "new" ? "no writable project available" : intent === "answer" && !question
        ? "no pending free-text question" : "task unavailable for voice actions");
    } else {
      session.phase = "confirming";
      session.deadline = setTimeout(() => this.fail(session, "confirmation expired"), OFFER_MS);
    }
  }

  private currentTarget({ task }: Session): Task | undefined {
    if (!task) return;
    const current = this.backend.task(task.id);
    if (current && current.env === task.env && current.project === task.project && current.title === task.title) return current;
  }

  private invalidOffer(session: Session, offer: VoiceOffer): string | undefined {
    if (!session.peer.canMutate()) return "voice grant required";
    if (offer.intent === "new") {
      const live = this.backend.projects(session.task?.id);
      if (offer.projects?.some((project) => !live.some(({ id, name }) => project.id === id && project.name === name))) {
        return "project expired";
      }
      if (session.task && !this.currentTarget(session)) return "task unavailable";
    } else if (offer.intent === "respond") {
      const task = this.currentTarget(session);
      if (!session.peer.canRespond?.()) return "respond grant required";
      if (!task || task.request?.id !== offer.request?.id) return "request expired";
    } else {
      const task = this.currentTarget(session);
      if (!task || !this.backend.canAct(task.id)) return "task unavailable";
      if (offer.intent === "answer" && this.backend.question(task.id) !== offer.question) return "question expired";
    }
  }

  refreshOffers(): void {
    for (const session of this.sessions.values()) {
      if (session.phase !== "confirming") continue;
      if (!session.peer.authenticated()) {
        this.drop(session);
        continue;
      }
      const offer = session.offers.get(session.id);
      const error = offer ? this.invalidOffer(session, offer.snapshot) : "confirmation expired";
      if (error) this.fail(session, error);
    }
  }

  private async confirm(session: Session, frame: Record<string, unknown>): Promise<void> {
    if (session.phase !== "confirming" || !session.peer.authenticated()) return;
    const offer = session.offers.get(session.id);
    if (!offer || frame.offer !== offer.token) {
      session.peer.send({ t: "voice.result", id: session.id, ok: false, error: "confirmation expired" });
      return;
    }
    const snapshot = offer.snapshot;
    const stale = this.invalidOffer(session, snapshot);
    if (stale) return this.fail(session, stale);
    if (frame.action !== snapshot.actionId) return this.fail(session, "invalid action");
    if (snapshot.intent === "respond") return this.confirmRespond(session, snapshot, frame.offer);
    const task = session.task?.id;
    let action: VoiceAction;
    if (snapshot.intent === "new") {
      const project = snapshot.projects?.find(({ id }) => id === frame.project);
      if (!project) return this.fail(session, "invalid project");
      action = { intent: "new", task, project: project.id };
    } else {
      if (!task) return this.fail(session, "task unavailable");
      if (snapshot.intent === "answer") {
        if (!snapshot.question) return this.fail(session, "question expired");
        action = { intent: "answer", task, question: snapshot.question };
      } else {
        action = { intent: "reply", task };
      }
    }
    const consumed = session.offers.consume(session.id, frame.offer);
    if (!consumed) return this.fail(session, "confirmation expired");
    session.phase = "dispatching";
    clearTimeout(session.deadline);
    session.deadline = setTimeout(() => this.fail(session, "dispatch timed out"), DEVICE_REPLY_MS);
    const signal = session.controller.signal;
    const canSend = () => !signal.aborted && performance.now() < consumed.expires &&
      session.peer.authenticated() && !this.invalidOffer(session, snapshot);
    let result: { text: string } | { error: string };
    try {
      result = await this.backend.dispatch(action, snapshot.text, canSend, signal);
    } catch {
      result = { error: "dispatch failed" };
    }
    this.audit(JSON.stringify({
      t: "voice.audit", at: nowSeconds(), task: task ?? null, action: action.intent,
      outcome: "error" in result ? result.error : "ok",
    }));
    this.notify(`Device voice ${action.intent}: ${"error" in result ? "failed" : "sent"}`);
    if ("error" in result) this.fail(session, result.error);
    else if (!signal.aborted) {
      session.peer.send({ t: "voice.result", id: session.id, ok: true, text: truncate(result.text, TEXT_BYTES) });
      this.drop(session);
    }
  }

  // ---- PoC companion (docs/conversation-modes.md) -------------------------------------------------

  private async homeTurn(session: Session, utterance: string, route: HomeRoute): Promise<void> {
    clearTimeout(session.deadline);
    const signal = session.controller.signal;
    session.phase = "dispatching";
    session.deadline = setTimeout(() => this.fail(session, "Light request timed out; outcome may be unknown. Check state before retrying."), 6000);
    if (!session.peer.send({ t: "voice.transcript", id: session.id, text: utterance, intent: "status", actions: [] })) return this.drop(session);
    const reply = "reply" in route ? route.reply : await this.home!.execute(route.proposal,
      () => !signal.aborted && session.peer.authenticated() && session.peer.canMutate(), signal);
    if ("proposal" in route) this.audit(JSON.stringify({ t: "voice.home.audit", at: nowSeconds(), action: route.proposal.action,
      outcome: reply.includes("unknown") ? "unknown" : reply.includes("accepted") ? "accepted" : "read-or-denied" }));
    if (signal.aborted || !session.peer.authenticated()) return this.drop(session);
    clearTimeout(session.deadline);
    session.phase = "playing";
    session.deadline = setTimeout(() => this.drop(session), 25_000);
    try {
      if (session.peer.send({ t: "voice.reply", id: session.id, text: truncate(reply, TEXT_BYTES) }) && session.peer.canPlay() && this.speech.available()) {
        const audio = await this.speech.synthesize(reply, signal);
        if (session.peer.canPlay()) await streamSpeech(audio, session.peer.send, signal);
      }
    } catch { /* Written result remains available. */ }
    finally { this.drop(session); }
  }

  private async converse(session: Session, utterance: string): Promise<void> {
    const signal = session.controller.signal;
    const companion = this.companion!;
    clearTimeout(session.deadline);
    session.deadline = setTimeout(() => this.fail(session, "companion timed out"), DEVICE_REPLY_MS);
    const live = this.currentTarget(session);
    const focusedContext = session.context ? await Promise.race([session.context, delay(1500)]) : undefined;
    const lookup = this.backend.lookup ? await this.backend.lookup({ text: utterance }, signal).catch(() => undefined) : undefined;
    const context = [focusedContext && truncate(focusedContext, 1500), lookup && `Cross-environment lookup (${lookup.kind}): ${lookup.text}`].filter(Boolean).join("\n");
    if (signal.aborted || !session.peer.authenticated()) return this.drop(session);
    const question = live && this.backend.question(live.id);
    const allowed: DraftKind[] = [];
    const canMutate = session.peer.canMutate();
    if (live && canMutate && this.backend.canAct(live.id)) allowed.push("send");
    if (live && canMutate && question) allowed.push("answer");
    const options = live?.request?.options ?? [];
    if (live?.request && options.length && session.peer.canRespond?.()) allowed.push("approve", "deny");
    if (canMutate) allowed.push("start");
    // Named lookups are read-only; never send a different project's instruction to the focused task.
    if (lookup?.kind === "context") allowed.length = 0;
    let turn;
    try {
      turn = lookup?.kind === "ambiguous" ? { mode: baseMode(live), say: lookup.text }
        : await companion.turn({ device: session.peer.device, task: live, utterance, context: context ?? undefined,
          status: this.backend.status(), allowed, signal });
    } catch {
      return this.fail(session, "companion unavailable");
    }
    if (signal.aborted || !session.peer.authenticated()) return this.drop(session);
    clearTimeout(session.deadline);
    const draft = lookup?.kind === "context" ? undefined : turn.draft;
    const target = session.task && { task: session.task.id, title: redact(session.task.title) };
    if (draft) {
      let snapshot: VoiceOffer | undefined;
      let intent: VoiceIntent = "reply";
      let label = "Send";
      if (draft.kind === "send" && live) snapshot = { text: draft.text, intent: "reply", actionId: "send" };
      else if (draft.kind === "answer" && live && question) {
        intent = "answer"; label = "Answer";
        snapshot = { text: draft.text, intent: "answer", actionId: "answer", question };
      } else if ((draft.kind === "approve" || draft.kind === "deny") && live?.request) {
        const yes = /^(?:accept|approve|allow|yes|ok|run|continue)/iu;
        const no = /^(?:decline|deny|reject|cancel|no|stop)/iu;
        const option = options.find(({ id, label }) => (draft.kind === "approve" ? yes : no).test(id) || (draft.kind === "approve" ? yes : no).test(label));
        if (option) {
          intent = "answer"; label = option.label;
          snapshot = { text: truncate(`${option.label}: ${live.request.summary}`, TEXT_BYTES), intent: "respond",
            actionId: draft.kind === "deny" ? "decline" : option.id, request: { id: live.request.id, option: option.id } };
        }
      } else if (draft.kind === "start") {
        const projects = this.backend.projects(live?.id).slice(0, 6).map(({ id, name }) => ({ id, name }));
        if (projects.length) {
          intent = "new"; label = "Start";
          snapshot = { text: draft.text, intent: "new", actionId: "start", projects };
        }
      }
      if (snapshot) {
        const offer = session.offers.issue(session.id, snapshot);
        if (!session.peer.send({
          t: "voice.transcript", id: session.id, text: snapshot.text, intent, mode: turn.mode,
          actions: [{ id: snapshot.actionId, label }], offer: offer.token, target,
          projects: snapshot.projects?.map(({ id, name }) => ({ id, name: redact(name) })),
        })) return this.drop(session);
        session.phase = "confirming";
        session.deadline = setTimeout(() => this.fail(session, "confirmation expired"), OFFER_MS);
        return;
      }
    }
    if (!session.peer.send({ t: "voice.transcript", id: session.id, text: utterance, intent: "status", actions: [], mode: turn.mode, target })) {
      return this.drop(session);
    }
    const reply = truncate(turn.say || "Okay.", TEXT_BYTES);
    session.phase = "playing";
    try {
      if (session.peer.send({ t: "voice.reply", id: session.id, text: reply, mode: turn.mode }) &&
          session.peer.canPlay() && this.speech.available()) {
        const audio = await this.speech.synthesize(reply, signal);
        if (session.peer.canPlay()) await streamSpeech(audio, session.peer.send, signal);
      }
    } catch {
      // The written reply stays on screen.
    } finally {
      this.drop(session);
    }
  }

  private async confirmRespond(session: Session, snapshot: VoiceOffer, token: unknown): Promise<void> {
    const task = session.task?.id;
    const request = snapshot.request;
    if (!task || !request || !this.backend.respond) return this.fail(session, "task unavailable");
    const consumed = session.offers.consume(session.id, token);
    if (!consumed) return this.fail(session, "confirmation expired");
    session.phase = "dispatching";
    clearTimeout(session.deadline);
    session.deadline = setTimeout(() => this.fail(session, "dispatch timed out"), DEVICE_REPLY_MS);
    const signal = session.controller.signal;
    const canSend = () => !signal.aborted && performance.now() < consumed.expires &&
      session.peer.authenticated() && !this.invalidOffer(session, snapshot);
    let result: { text: string } | { error: string };
    try {
      result = await this.backend.respond({ task, request: request.id, option: request.option }, canSend);
    } catch {
      result = { error: "dispatch failed" };
    }
    this.audit(JSON.stringify({ t: "voice.audit", at: nowSeconds(), task, action: "respond",
      outcome: "error" in result ? result.error : "ok" }));
    this.notify(`Device voice decision: ${"error" in result ? "failed" : "sent"}`);
    if ("error" in result) this.fail(session, result.error);
    else if (!signal.aborted) {
      session.peer.send({ t: "voice.result", id: session.id, ok: true, text: truncate(result.text, TEXT_BYTES) });
      this.drop(session);
    }
  }
}
