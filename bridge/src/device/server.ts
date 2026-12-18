import { advertiseBridge } from "./discovery.js";
import { EventEmitter } from "node:events";
import WebSocket from "ws";
import { truncate } from "../core/limits.js";
import {
  BRIDGE_VERSION, clockFields, DEVICE_PORT, FRAME_BYTES, integer, nowSeconds, PROTOCOL_VERSION, record, string,
} from "../core/protocol.js";
import type { BridgeFrame, DeviceResponse, DeviceSettings, Notice, RespondError, Task } from "../core/protocol.js";
import type { StateStore } from "../core/state.js";
import type { VoicePeer, VoiceSessions } from "../voice/session.js";
import { DeviceRegistry, type DeviceGrant, type Principal, type RegistryView, V2_ID } from "./registry.js";
import { Offers } from "./offers.js";
import { GATEWAY_PORT } from "./gateway.js";
import { DeviceTransport } from "./transport.js";
import { notifyDeviceAction } from "./action-notification.js";
import { redact, redactedSummary } from "../core/redact.js";

interface DeviceSession {
  id: string;
  principal: Principal;
  grants: DeviceGrant[];
  helloDeadline?: NodeJS.Timeout;
  host?: string;
  viaGateway?: boolean;
  hello: boolean;
  board?: string;
  fw?: string;
  focus: string | null;
  status?: DeviceTelemetry;
  lastSeen: number;
  logWindow: number;
  logCount: number;
  crash: boolean;
  offers: Offers<RequestSnapshot>;
  voice?: VoicePeer;
}

type RequestSnapshot = { env: string; request: NonNullable<Task["request"]> };

export interface DeviceStatus {
  id: string;
  connected: boolean;
  label?: string;
  grants: DeviceGrant[];
  host?: string;
  viaGateway?: boolean;
  board?: string;
  fw?: string;
  focus?: string | null;
  status?: DeviceTelemetry;
  lastSeen?: number;
}

interface DeviceTelemetry {
  batt?: number;
  charging?: boolean;
  rssi?: number;
  heap?: number;
  uptime?: number;
}

export interface DeviceLog {
  at: number;
  lvl: string;
  tag: string;
  msg: string;
}

interface ServerOptions {
  settings?: DeviceSettings;
  notifications?: Notice["kind"][];
  crash?: (device: string, frame: Record<string, unknown>) => void;
  respond?: (input: DeviceResponse, canSend: () => boolean) => Promise<RespondError | undefined>;
  voice?: VoiceSessions;
  legacy?: ReadonlySet<string>;
  notifyAction?: (message: string) => void;
}

export const LOG_LEVELS = ["V", "D", "I", "W", "E"];
const LOG_CAPACITY = 512;
const WIRE_ID = /^[a-zA-Z0-9_-]{1,24}$/u;

function send(socket: WebSocket, frame: BridgeFrame | Buffer): boolean {
  if (socket.readyState !== WebSocket.OPEN) return false;
  const data = Buffer.isBuffer(frame) ? frame : JSON.stringify(frame);
  if (Buffer.byteLength(data) > FRAME_BYTES) throw new Error("Device frame exceeded its wire budget");
  if (socket.bufferedAmount > 256 * 1024) {
    socket.terminate();
    return false;
  }
  socket.send(data);
  return true;
}

export class DeviceServer {
  private readonly transport: DeviceTransport;
  private gateway?: DeviceTransport;
  private bridgeId = "";
  private readonly claims = new Map<string, { task: string; request: string; env: string }>();
  private readonly lastSeen = new Map<string, Pick<DeviceStatus, "fw" | "status" | "lastSeen">>();
  private readonly sessions = new Map<WebSocket, DeviceSession>();
  private readonly voicePeers = new Map<string, VoicePeer>();
  private readonly responseRates = new Map<string, { started: number; count: number }>();
  private readonly history: ({ id: string; line: DeviceLog } | undefined)[] = new Array(LOG_CAPACITY);
  private logIndex = 0;
  readonly logs = new EventEmitter<{ log: [id: string, line: DeviceLog] }>();
  private stopAdvertising?: () => void;
  private timer?: NodeJS.Timeout;

  constructor(
    private readonly registry: DeviceRegistry,
    private readonly state: StateStore,
    private readonly warn: (message: string) => void = () => {},
    private readonly options: ServerOptions = {},
  ) {
    this.transport = new DeviceTransport(registry, options.legacy ?? new Set(), (socket, principal, host) => {
      this.connect(socket, {
        id: principal.id, principal, host, grants: [], hello: false, focus: null, lastSeen: Date.now(),
        logWindow: 0, logCount: 0, crash: false, offers: new Offers(),
      });
    });
  }

  // The TCP peer here is a relay. Never use its IP for info, reboot or OTA.
  async startGateway(host: string, port = GATEWAY_PORT): Promise<number> {
    if (this.gateway) throw new Error("Gateway listener already running");
    this.gateway = new DeviceTransport(this.registry, new Set(), (socket, principal) => {
      this.connect(socket, {
        id: principal.id, principal, viaGateway: true, grants: [], hello: false, focus: null, lastSeen: Date.now(),
        logWindow: 0, logCount: 0, crash: false, offers: new Offers(),
      });
    });
    try {
      return await this.gateway.start(port, host);
    } catch (error) {
      this.gateway = undefined;
      throw error;
    }
  }

  async start({ host, port = DEVICE_PORT, advertise = true }: { host?: string; port?: number; advertise?: boolean } = {}): Promise<number> {
    this.bridgeId = this.registry.ensureV2().bridge_id;
    const bound = await this.transport.start(port, host);
    if (advertise) this.stopAdvertising = advertiseBridge(bound, this.bridgeId, this.warn);
    this.timer = setInterval(() => this.ping(), 15_000);
    return bound;
  }

  async close(): Promise<void> {
    clearInterval(this.timer);
    for (const socket of this.sessions.keys()) socket.terminate();
    this.stopAdvertising?.();
    this.stopAdvertising = undefined;
    await Promise.all([this.transport.close(), this.gateway?.close()]);
  }

  publish(frames: BridgeFrame[]): void {
    this.options.voice?.refreshOffers();
    for (const [key, claim] of this.claims) {
      const task = this.state.task(claim.task);
      if (task ? task.request?.id !== claim.request : this.state.current.envs.some(({ id, online }) => id === claim.env && online)) {
        this.claims.delete(key);
      }
    }
    const registry = this.registrySnapshot();
    for (const [socket, session] of this.sessions) {
      if (!this.authenticated(session, registry)) this.disconnect(socket, session);
      else session.offers.retain((id, offer) => this.matchesLive(id, offer));
    }
    if (!frames.length) return;
    if (frames.some((frame) => frame.t === "state" || frame.t === "task.del")) {
      const visible = new Set(this.state.current.tasks.map((task) => task.id));
      for (const session of this.sessions.values()) {
        if (session.focus && !visible.has(session.focus)) session.focus = null;
      }
    }
    for (const frame of frames) {
      if (frame.t === "notify" && this.options.notifications && !this.options.notifications.includes(frame.kind)) continue;
      for (const [socket, session] of this.sessions) if (session.hello) this.sendTo(socket, session, frame);
    }
  }

  configure(settings: DeviceSettings, notifications: Notice["kind"][]): void {
    this.options.settings = settings;
    this.options.notifications = notifications;
    this.publish([{ t: "settings", values: settings }]);
  }

  replayLogs(device: string, since: number): DeviceLog[] {
    return [...this.history.slice(this.logIndex), ...this.history.slice(0, this.logIndex)]
      .flatMap((entry) => entry?.id === device && entry.line.at >= since ? [entry.line] : []);
  }

  devices(): DeviceStatus[] {
    const devices = new Map<string, DeviceStatus>();
    const snapshot = this.registry.snapshot();
    for (const [id, stored] of snapshot.devices) {
      devices.set(id, { id, label: stored.label, connected: false, grants: stored.grants, board: stored.board,
        host: "legacy" in stored ? stored.host : undefined, ...this.lastSeen.get(id) });
    }
    for (const session of this.sessions.values()) {
      const stored = devices.get(session.id);
      if (!session.hello || !stored || !this.authenticated(session, snapshot)) continue;
      devices.set(session.id, {
        ...stored, connected: true, host: session.host, viaGateway: session.viaGateway,
        board: session.board, fw: session.fw, focus: session.focus, status: session.status, lastSeen: session.lastSeen,
      });
    }
    return [...devices.values()];
  }

  private connect(socket: WebSocket, session: DeviceSession): void {
    this.publish(this.state.refresh());
    for (const [previous, current] of this.sessions) {
      if (current.id === session.id) this.disconnect(previous, current);
    }
    this.sessions.set(socket, session);
    session.grants = this.registrySnapshot()?.devices.get(session.id)?.grants ?? [];
    session.helloDeadline = setTimeout(() => this.disconnect(socket, session), 10_000);
    const voice = "token" in session.principal ? undefined : this.options.voice?.capabilities(session.grants.includes("voice"));
    if (voice) {
      session.voice = {
        device: session.id,
        authenticated: () => socket.readyState === WebSocket.OPEN &&
          this.voicePeers.get(session.id) === session.voice && this.authenticated(session),
        canMutate: () => this.hasGrant(session, "voice"),
        canRespond: () => Boolean(this.options.respond) && this.hasGrant(session, "respond"),
        canPlay: () => this.soundAllowed(),
        send: (frame) => send(socket, frame),
      };
    }
    socket.on("error", () => socket.terminate());
    socket.on("close", () => this.disconnect(socket, session));
    socket.on("message", (data, binary) => {
      if (!this.authenticated(session)) return this.disconnect(socket, session);

      if (binary) {
        if (session.hello && session.voice && Buffer.isBuffer(data)) this.options.voice?.audio(session.voice, data);
        return;
      }
      try {
        this.receive(socket, session, record(JSON.parse(data.toString())));
      } catch {
        // Ignore malformed JSON and unknown device frames.
      }
    });
    send(socket, { t: "hello", v: PROTOCOL_VERSION, bridge: BRIDGE_VERSION,
      bridge_id: "token" in session.principal ? undefined : this.bridgeId, ...clockFields(), envs: this.state.current.envs, voice });
  }

  private disconnect(socket: WebSocket, session: DeviceSession): void {
    clearTimeout(session.helloDeadline);
    session.offers.clear();
    if (session.voice) this.options.voice?.disconnect(session.voice);
    if (this.voicePeers.get(session.id) === session.voice) this.voicePeers.delete(session.id);
    if (this.sessions.delete(socket) && session.hello && this.authenticated(session)) {
      this.lastSeen.set(session.id, { fw: session.fw, status: session.status, lastSeen: session.lastSeen });
    }
    socket.terminate();
  }

  private sendTo(socket: WebSocket, session: DeviceSession, frame: BridgeFrame): void {
    if (frame.t === "task.del") session.offers.delete(frame.id);
    const project = (task: Task): Task => {
      if (!task.request) return task;
      const { context, options, offer: _offer, ...request } = task.request;
      const summary = redactedSummary(request.summary);
      const detail = request.detail === undefined ? undefined : truncate(redact(request.detail), 280);
      const presented = { ...request, summary, detail };
      const usable = this.options.respond && context && detail && summary === request.summary &&
        detail === request.detail && options?.length && session.grants.includes("respond") &&
        !this.claims.has(this.claimKey(task.env, request.id));
      if (!usable) {
        session.offers.delete(task.id);
        return { ...task, request: presented };
      }
      const offer = session.offers.issue(task.id, { env: task.env, request: task.request });
      return { ...task, request: { ...presented, options, offer: offer.token } };
    };
    if (frame.t === "state") frame = { ...frame, tasks: frame.tasks.map(project) };
    else if (frame.t === "task") frame = { ...frame, task: project(frame.task) };
    send(socket, frame);
  }

  private claimKey(env: string, request: string): string { return JSON.stringify([env, request]); }

  private matchesLive(task: string, snapshot: RequestSnapshot): boolean {
    const current = this.state.current.tasks.find(({ id }) => id === task);
    return current?.env === snapshot.env && JSON.stringify(current.request) === JSON.stringify(snapshot.request);
  }

  private receive(socket: WebSocket, session: DeviceSession, frame: Record<string, unknown>): void {
    if (frame.t === "hello") {
      if (session.hello) return;
      const { principal } = session;
      const matches = "token" in principal ? frame.device === principal.id :
        frame.device_id === principal.id && frame.gen === principal.generation && frame.tv === 2;
      if (frame.v !== PROTOCOL_VERSION || !matches) {
        this.disconnect(socket, session);
        return;
      }
      clearTimeout(session.helloDeadline);
      session.hello = true;
      session.board = truncate(string(frame.board), 32);
      session.fw = truncate(string(frame.fw), 24);
      const previous = this.voicePeers.get(session.id);
      if (previous) this.options.voice?.disconnect(previous);
      if (session.voice) this.voicePeers.set(session.id, session.voice);
      else this.voicePeers.delete(session.id);
      this.sendTo(socket, session, this.state.current);
      if (this.options.settings) send(socket, { t: "settings", values: this.options.settings });
    } else if (!session.hello) {
      return;
    } else if (frame.t === "focus") {
      if (frame.task === null) session.focus = null;
      else if (typeof frame.task === "string" && this.state.current.tasks.some((task) => task.id === frame.task)) {
        session.focus = frame.task;
      }
    } else if (frame.t === "log") {
      this.log(session, frame);
    } else if (frame.t === "crash") {
      if (!session.crash && this.authenticated(session)) {
        session.crash = true;
        try { this.options.crash?.(session.id, frame); } catch { this.warn("Could not save a device crash report"); }
      }
    } else if (frame.t === "respond") {
      const task = string(frame.task);
      const request = string(frame.request);
      const option = string(frame.option);
      const offer = string(frame.offer);
      if (WIRE_ID.test(task) && WIRE_ID.test(request) && WIRE_ID.test(option)) {
        void this.respond(socket, session, { task, request, option, offer });
      }
    } else if (frame.t === "voice.start" || frame.t === "voice.end" || frame.t === "voice.cancel" || frame.t === "voice.confirm") {
      if (session.voice) this.options.voice?.receive(session.voice, frame);
    } else if (frame.t === "status") {
      const batt = integer(frame.batt);
      session.status = {
        batt: batt !== undefined && batt <= 100 ? batt : undefined,
        charging: typeof frame.charging === "boolean" ? frame.charging : undefined,
        rssi: typeof frame.rssi === "number" && Number.isSafeInteger(frame.rssi) ? frame.rssi : undefined,
        heap: integer(frame.heap),
        uptime: integer(frame.uptime),
      };
    } else if (frame.t !== "pong" && frame.t !== "ack") {
      return;
    }
    session.lastSeen = Date.now();
  }

  private registrySnapshot(): RegistryView | null {
    try { return this.registry.snapshot(); } catch { return null; }
  }

  private authenticated(session: DeviceSession, snapshot = this.registrySnapshot()): boolean {
    return snapshot?.bridge_id === this.bridgeId && Boolean(this.registry.authorize(session.principal, snapshot));
  }

  private hasGrant(session: DeviceSession, grant: DeviceGrant): boolean {
    const snapshot = this.registrySnapshot();
    return this.authenticated(session, snapshot) && snapshot?.devices.get(session.id)?.grants.some((value) => value === grant) === true;
  }

  registryChanged(): void {
    const snapshot = this.registrySnapshot();
    for (const id of this.lastSeen.keys()) if (!snapshot?.devices.has(id)) this.lastSeen.delete(id);
    for (const [socket, session] of this.sessions) {
      if (!this.authenticated(session, snapshot)) this.disconnect(socket, session);
      else {
        const grants: DeviceGrant[] = snapshot!.devices.get(session.id)!.grants;
        if (grants.join() === session.grants.join()) continue;
        session.grants = grants;
        session.offers.clear();
        if (!grants.includes("voice") && session.voice) this.options.voice?.disconnect(session.voice);
        if (session.hello) this.sendTo(socket, session, this.state.current);
      }
    }
  }

  private soundAllowed(): boolean {
    const settings = this.options.settings;
    if (!settings) return true;
    if (!settings.sound || !settings.volume) return false;
    const { quiet_start: start, quiet_end: end } = settings;
    if (start === end) return true;
    const now = new Date();
    const minute = now.getHours() * 60 + now.getMinutes();
    return start < end ? minute < start || minute >= end : minute >= end && minute < start;
  }

  private async respond(socket: WebSocket, session: DeviceSession, input: DeviceResponse): Promise<void> {
    const rate = this.responseRates.get(session.id) ?? { started: 0, count: 0 };
    if (Date.now() - rate.started >= 10_000) {
      rate.started = Date.now();
      rate.count = 0;
    }
    this.responseRates.set(session.id, rate);
    const attempt = ++rate.count;
    const current = session.offers.get(input.task, input.offer);
    let error: RespondError | undefined;
    if (attempt > 5) error = "rate limited";
    else if (!this.hasGrant(session, "respond") || !this.options.respond) error = "disabled";
    else if (!current || !V2_ID.test(input.offer ?? "") ||
        current.snapshot.request.id !== input.request || !this.matchesLive(input.task, current.snapshot)) error = "expired";
    else {
      const key = this.claimKey(current.snapshot.env, input.request);
      if (this.claims.has(key)) error = "already answered";
      else {
        const consumed = session.offers.consume(input.task, input.offer,
          ({ request }) => request.options?.some(({ id }) => id === input.option) === true);
        if (!consumed) error = "invalid option";
        else {
          this.claims.set(key, { task: input.task, request: input.request, env: consumed.snapshot.env });
          for (const other of this.sessions.values()) {
            other.offers.retain((_task, { env, request }) => this.claimKey(env, request.id) !== key);
          }
          const canSend = () => socket.readyState === WebSocket.OPEN && this.sessions.get(socket) === session &&
            this.hasGrant(session, "respond") && performance.now() < consumed.expires &&
            this.matchesLive(input.task, consumed.snapshot);
          try {
            error = await this.options.respond(input, canSend);
          } catch {
            error = "dispatch failed";
          }
          // Keep ambiguous deliveries claimed until the upstream request settles.
          if (error && error !== "dispatch failed" && error !== "already answered") this.claims.delete(key);
          const action = consumed.snapshot.request.kind === "question" ? "answer"
            : input.option === "accept" ? "approval" : "denial";
          (this.options.notifyAction ?? notifyDeviceAction)(`Device ${action}: ${error ? "failed" : "sent"}`);
        }
      }
    }
    if (attempt <= 6) this.warn(JSON.stringify({
      t: "respond.audit", at: nowSeconds(), device: session.id,
      task: current?.snapshot.request.id === input.request ? input.task : undefined,
      option: current?.snapshot.request.options?.some(({ id }) => id === input.option) ? input.option : undefined,
      outcome: error ?? "ok",
    }));
    send(socket, error
      ? { t: "respond.result", request: input.request, ok: false, error }
      : { t: "respond.result", request: input.request, ok: true });
    // A stale token must not strand a still-pending request: resend it with a fresh offer.
    if (error === "expired") {
      const task = this.state.task(input.task);
      if (task?.request) this.sendTo(socket, session, { t: "task", seq: this.state.current.seq, task });
    }
  }

  private log(session: DeviceSession, frame: Record<string, unknown>): void {
    const now = nowSeconds();
    if (session.logWindow !== now) {
      session.logWindow = now;
      session.logCount = 0;
    }
    if (++session.logCount > 20 || typeof frame.msg !== "string") return;
    const level = string(frame.lvl).toUpperCase();
    const line = {
      at: now,
      lvl: LOG_LEVELS.includes(level) ? level : "I",
      tag: truncate(redact(string(frame.tag)), 32),
      msg: truncate(redact(frame.msg), 512),
    };
    this.history[this.logIndex] = { id: session.id, line };
    this.logIndex = (this.logIndex + 1) % LOG_CAPACITY;
    this.logs.emit("log", session.id, line);
  }

  private ping(): void {
    this.publish(this.state.refresh());
    this.registryChanged();
    for (const [id, rate] of this.responseRates) if (Date.now() - rate.started >= 10_000) this.responseRates.delete(id);
    const frame = { t: "ping", ...clockFields() } as const;
    for (const [socket, session] of this.sessions) {
      if (Date.now() - session.lastSeen >= 45_000) this.disconnect(socket, session);
      else if (session.hello) {
        send(socket, frame);
        this.renewOffers(socket, session);
      }
    }
  }

  /** Keep a long-pending request answerable: resend tasks whose offer is past half-life. */
  private renewOffers(socket: WebSocket, session: DeviceSession): void {
    for (const id of session.offers.keys()) {
      if (!session.offers.renewable(id)) continue;
      const task = this.state.task(id);
      if (task?.request) this.sendTo(socket, session, { t: "task", seq: this.state.current.seq, task });
    }
  }
}
