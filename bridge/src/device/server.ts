import { randomBytes } from "node:crypto";
import { EventEmitter } from "node:events";
import { createServer } from "node:http";
import Bonjour from "bonjour-service";
import WebSocket, { WebSocketServer } from "ws";
import { truncate } from "../core/limits.js";
import {
  BRIDGE_VERSION, clockFields, DEVICE_PATH, DEVICE_PORT, FRAME_BYTES, integer, nowSeconds, PROTOCOL_VERSION, record, string,
} from "../core/protocol.js";
import type { BridgeFrame, DeviceResponse, DeviceSettings, Notice, RespondError, Task } from "../core/protocol.js";
import type { StateStore } from "../core/state.js";
import type { VoicePeer, VoiceSessions } from "../voice/session.js";
import { DeviceRegistry, type DeviceGrant } from "./registry.js";

interface DeviceSession {
  id: string;
  auth: string;
  host?: string;
  hello: boolean;
  board?: string;
  fw?: string;
  focus: string | null;
  status?: DeviceTelemetry;
  lastSeen: number;
  logWindow: number;
  logCount: number;
  crash: boolean;
  offers: Map<string, NonNullable<Task["request"]>>;
  voice?: VoicePeer;
}

export interface DeviceStatus {
  id: string;
  connected: boolean;
  grants: DeviceGrant[];
  host?: string;
  board?: string;
  fw?: string;
  focus?: string | null;
  status?: DeviceTelemetry;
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
  private readonly http = createServer((_req, res) => res.writeHead(404).end());
  private readonly wss = new WebSocketServer({ noServer: true, maxPayload: FRAME_BYTES });
  private readonly sessions = new Map<WebSocket, DeviceSession>();
  private readonly voicePeers = new Map<string, VoicePeer>();
  private readonly responseRates = new Map<string, { started: number; count: number }>();
  private readonly history: ({ id: string; line: DeviceLog } | undefined)[] = new Array(LOG_CAPACITY);
  private logIndex = 0;
  readonly logs = new EventEmitter<{ log: [id: string, line: DeviceLog] }>();
  private advertisement?: Bonjour;
  private timer?: NodeJS.Timeout;

  constructor(
    private readonly registry: DeviceRegistry,
    private readonly state: StateStore,
    private readonly warn: (message: string) => void = () => {},
    private readonly options: ServerOptions = {},
  ) {
    this.http.on("upgrade", (request, socket, head) => {
      if (request.url?.split("?")[0] !== DEVICE_PATH) {
        socket.end("HTTP/1.1 404 Not Found\r\nConnection: close\r\n\r\n");
        return;
      }

      const auth = request.headers.authorization;
      let id: string | undefined;
      try {
        id = this.registry.authenticate(auth);
      } catch {
        this.warn("Could not read the device registry for WebSocket authentication");
      }
      if (!id || !auth) {
        socket.end("HTTP/1.1 401 Unauthorized\r\nConnection: close\r\n\r\n");
        return;
      }

      const host = request.socket.remoteAddress?.replace(/^::ffff:/u, "");
      this.wss.handleUpgrade(request, socket, head, (client) => {
        this.connect(client, {
          id, auth, host, hello: false, focus: null, lastSeen: Date.now(), logWindow: 0, logCount: 0,
          crash: false, offers: new Map(),
        });
      });
    });
  }

  async start({ host, port = DEVICE_PORT, advertise = true }: { host?: string; port?: number; advertise?: boolean } = {}): Promise<number> {
    await new Promise<void>((resolve, reject) => {
      const onError = (error: Error) => reject(error);
      this.http.once("error", onError);
      this.http.listen(port, host, () => {
        this.http.off("error", onError);
        resolve();
      });
    });
    const address = this.http.address();
    if (!address || typeof address === "string") throw new Error("Invalid device listening address");

    if (advertise) {
      this.advertisement = new Bonjour({}, () => this.warn("mDNS failed. Devices can connect using a fixed bridge address."));
      const suffix = randomBytes(4).toString("hex");
      this.advertisement.publish({
        name: `AgentPebble-${suffix}`, host: `agentpebble-${suffix}.local`,
        type: "agentpebble", protocol: "tcp", port: address.port,
        txt: { v: String(PROTOCOL_VERSION), path: DEVICE_PATH },
      });
    }
    this.timer = setInterval(() => this.ping(), 15_000);
    return address.port;
  }

  async close(): Promise<void> {
    clearInterval(this.timer);
    for (const socket of this.sessions.keys()) socket.terminate();
    this.wss.close();
    if (this.advertisement) {
      const advertisement = this.advertisement;
      advertisement.unpublishAll(() => advertisement.destroy());
      this.advertisement = undefined;
    }
    if (this.http.listening) {
      await new Promise<void>((resolve) => this.http.close(() => resolve()));
    }
  }

  publish(frames: BridgeFrame[]): void {
    if (frames.some((frame) => frame.t === "state" || frame.t === "task.del")) {
      const visible = new Set(this.state.current.tasks.map((task) => task.id));
      for (const session of this.sessions.values()) {
        if (session.focus && !visible.has(session.focus)) session.focus = null;
      }
    }
    for (const frame of frames) {
      if (frame.t === "notify" && this.options.notifications && !this.options.notifications.includes(frame.kind)) continue;
      for (const [socket, session] of this.sessions) this.sendTo(socket, session, frame);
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
    for (const [id, stored] of this.registry.read()) {
      devices.set(id, { id, connected: false, grants: stored.grants ?? ["display"], board: stored.board, host: stored.host });
    }
    for (const session of this.sessions.values()) {
      const stored = devices.get(session.id);
      if (!session.hello || !stored) continue;
      devices.set(session.id, {
        ...stored, connected: true, host: session.host,
        board: session.board, fw: session.fw, focus: session.focus, status: session.status,
      });
    }
    return [...devices.values()];
  }

  private connect(socket: WebSocket, session: DeviceSession): void {
    this.publish(this.state.refresh());
    this.sessions.set(socket, session);
    const voice = this.options.voice?.capabilities(this.hasGrant(session, "voice"));
    if (voice) {
      session.voice = {
        device: session.id,
        authenticated: () => socket.readyState === WebSocket.OPEN &&
          this.voicePeers.get(session.id) === session.voice && this.authenticated(session),
        canMutate: () => this.hasGrant(session, "voice"),
        canPlay: () => this.soundAllowed(),
        send: (frame) => send(socket, frame),
      };
    }
    socket.on("error", () => socket.terminate());
    socket.on("close", () => {
      if (session.voice) this.options.voice?.disconnect(session.voice);
      if (this.voicePeers.get(session.id) === session.voice) this.voicePeers.delete(session.id);
      this.sessions.delete(socket);
    });
    socket.on("message", (data, binary) => {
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
    send(socket, { t: "hello", v: PROTOCOL_VERSION, bridge: BRIDGE_VERSION, ...clockFields(), envs: this.state.current.envs, voice });
    this.sendTo(socket, session, this.state.current);
    if (this.options.settings) send(socket, { t: "settings", values: this.options.settings });
  }

  private sendTo(socket: WebSocket, session: DeviceSession, frame: BridgeFrame): void {
    if (frame.t === "state") session.offers.clear();
    if (frame.t === "task.del") session.offers.delete(frame.id);
    const tasks = frame.t === "state" ? frame.tasks : frame.t === "task" ? [frame.task] : [];
    if (tasks.some(({ request }) => request?.options?.length) && !this.hasGrant(session, "respond")) {
      const readOnly = (task: Task): Task => task.request?.options ?
        { ...task, request: { ...task.request, options: undefined } } : task;
      if (frame.t === "state") frame = { ...frame, tasks: frame.tasks.map(readOnly) };
      else if (frame.t === "task") frame = { ...frame, task: readOnly(frame.task) };
    }
    const offered = frame.t === "state" ? frame.tasks : frame.t === "task" ? [frame.task] : [];
    for (const { id, request } of offered) {
      if (request?.options?.length) session.offers.set(id, request);
      else session.offers.delete(id);
    }
    send(socket, frame);
  }

  private receive(socket: WebSocket, session: DeviceSession, frame: Record<string, unknown>): void {
    if (frame.t === "hello") {
      if (session.hello) return;
      if (frame.v !== PROTOCOL_VERSION || frame.device !== session.id) {
        socket.close(1008, "Device identity or protocol mismatch");
        return;
      }
      session.hello = true;
      session.board = truncate(string(frame.board), 32);
      session.fw = truncate(string(frame.fw), 24);
      const previous = this.voicePeers.get(session.id);
      if (previous) this.options.voice?.disconnect(previous);
      if (session.voice) this.voicePeers.set(session.id, session.voice);
      else this.voicePeers.delete(session.id);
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
      if (WIRE_ID.test(task) && WIRE_ID.test(request) && WIRE_ID.test(option)) {
        void this.respond(socket, session, { task, request, option });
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

  private authenticated(session: DeviceSession): boolean {
    try { return this.registry.authenticate(session.auth) === session.id; } catch { return false; }
  }

  private hasGrant(session: DeviceSession, grant: DeviceGrant): boolean {
    try { return this.registry.hasGrant(session.id, session.auth, grant); } catch { return false; }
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
    if (!this.authenticated(session)) {
      socket.close(1008, "Device pairing revoked");
      return;
    }
    const rate = this.responseRates.get(session.id) ?? { started: 0, count: 0 };
    if (Date.now() - rate.started >= 10_000) {
      rate.started = Date.now();
      rate.count = 0;
    }
    this.responseRates.set(session.id, rate);
    const live = () => this.state.current.tasks.find(({ id }) => id === input.task)?.request;
    const offered = session.offers.get(input.task);
    const validOption = offered?.id === input.request && offered.options?.some(({ id }) => id === input.option);
    const canSend = () => validOption === true && socket.readyState === WebSocket.OPEN && this.hasGrant(session, "respond") &&
      session.offers.get(input.task)?.id === input.request && live()?.id === input.request &&
      live()?.options?.some(({ id }) => id === input.option) === true;
    let error: RespondError | undefined;
    const attempt = ++rate.count;
    if (attempt > 5) error = "rate limited";
    else if (!this.hasGrant(session, "respond")) error = "disabled";
    else if (live()?.id !== input.request) error = "expired";
    else if (live()?.options?.length && !validOption) error = "invalid option";
    else {
      try {
        error = this.options.respond ? await this.options.respond(input, canSend) : "disabled";
      } catch {
        error = "dispatch failed";
      }
    }
    // Bound audit output even when a paired device sends a burst of bad frames.
    if (attempt <= 6) this.warn(JSON.stringify({
      t: "respond.audit", at: nowSeconds(), device: session.id,
      task: live()?.id === input.request || offered?.id === input.request ? input.task : undefined,
      option: validOption ? input.option : undefined, outcome: error ?? "ok",
    }));
    send(socket, error
      ? { t: "respond.result", request: input.request, ok: false, error }
      : { t: "respond.result", request: input.request, ok: true });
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
      tag: truncate(string(frame.tag).replace(/[a-f0-9]{64}/giu, "[redacted]"), 32),
      msg: truncate(frame.msg.replace(/[a-f0-9]{64}/giu, "[redacted]"), 512),
    };
    this.history[this.logIndex] = { id: session.id, line };
    this.logIndex = (this.logIndex + 1) % LOG_CAPACITY;
    this.logs.emit("log", session.id, line);
  }

  private ping(): void {
    this.publish(this.state.refresh());
    let devices;
    try {
      devices = this.registry.read();
    } catch {
      this.warn("Could not reload the device registry");
      return;
    }
    for (const [id, rate] of this.responseRates) if (Date.now() - rate.started >= 10_000) this.responseRates.delete(id);
    const frame = { t: "ping", ...clockFields() } as const;
    for (const [socket, session] of this.sessions) {
      if (Date.now() - session.lastSeen >= 45_000 || this.registry.authenticate(session.auth, devices) !== session.id) {
        socket.terminate();
      } else {
        send(socket, frame);
      }
    }
  }
}
