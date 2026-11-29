import { randomBytes } from "node:crypto";
import { EventEmitter } from "node:events";
import { createServer } from "node:http";
import Bonjour from "bonjour-service";
import WebSocket, { WebSocketServer } from "ws";
import { truncate } from "../core/limits.js";
import {
  BRIDGE_VERSION, DEVICE_PATH, DEVICE_PORT, FRAME_BYTES, integer, nowSeconds, PROTOCOL_VERSION, record, string,
} from "../core/protocol.js";
import type { BridgeFrame } from "../core/protocol.js";
import type { StateStore } from "../core/state.js";
import { DeviceRegistry } from "./registry.js";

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
}

export interface DeviceStatus {
  id: string;
  connected: boolean;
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

function send(socket: WebSocket, frame: BridgeFrame): void {
  if (socket.readyState !== WebSocket.OPEN) return;
  const json = JSON.stringify(frame);
  if (Buffer.byteLength(json) > FRAME_BYTES) throw new Error("Device frame exceeded its wire budget");
  if (socket.bufferedAmount > 256 * 1024) socket.terminate();
  else socket.send(json);
}

export class DeviceServer {
  private readonly http = createServer((_req, res) => res.writeHead(404).end());
  private readonly wss = new WebSocketServer({ noServer: true, maxPayload: FRAME_BYTES });
  private readonly sessions = new Map<WebSocket, DeviceSession>();
  readonly logs = new EventEmitter<{ log: [id: string, line: DeviceLog] }>();
  private advertisement?: Bonjour;
  private timer?: NodeJS.Timeout;

  constructor(
    private readonly registry: DeviceRegistry,
    private readonly state: StateStore,
    private readonly warn: (message: string) => void = () => {},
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
        this.connect(client, { id, auth, host, hello: false, focus: null, lastSeen: Date.now(), logWindow: 0, logCount: 0 });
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
      for (const socket of this.sessions.keys()) send(socket, frame);
    }
  }

  devices(): DeviceStatus[] {
    const devices = new Map<string, DeviceStatus>();
    for (const [id, stored] of this.registry.read()) {
      devices.set(id, { id, connected: false, board: stored.board, host: stored.host });
    }
    for (const session of this.sessions.values()) {
      if (!session.hello || !devices.has(session.id)) continue;
      devices.set(session.id, {
        id: session.id, connected: true, host: session.host,
        board: session.board, fw: session.fw, focus: session.focus, status: session.status,
      });
    }
    return [...devices.values()];
  }

  private connect(socket: WebSocket, session: DeviceSession): void {
    this.publish(this.state.refresh());
    this.sessions.set(socket, session);
    socket.on("error", () => socket.terminate());
    socket.on("close", () => this.sessions.delete(socket));
    socket.on("message", (data, binary) => {
      if (binary) return;
      try {
        this.receive(socket, session, record(JSON.parse(data.toString())));
      } catch {
        // Ignore malformed JSON and unknown device frames.
      }
    });
    send(socket, { t: "hello", v: PROTOCOL_VERSION, bridge: BRIDGE_VERSION, now: nowSeconds(), envs: this.state.current.envs });
    send(socket, this.state.current);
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
    } else if (!session.hello) {
      return;
    } else if (frame.t === "focus") {
      if (frame.task === null) session.focus = null;
      else if (typeof frame.task === "string" && this.state.current.tasks.some((task) => task.id === frame.task)) {
        session.focus = frame.task;
      }
    } else if (frame.t === "log") {
      this.log(session, frame);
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

  private log(session: DeviceSession, frame: Record<string, unknown>): void {
    const now = nowSeconds();
    if (session.logWindow !== now) {
      session.logWindow = now;
      session.logCount = 0;
    }
    if (++session.logCount > 20 || typeof frame.msg !== "string" || !this.logs.listenerCount("log")) return;
    this.logs.emit("log", session.id, {
      at: now,
      lvl: truncate(string(frame.lvl, "I"), 1),
      tag: truncate(string(frame.tag).replace(/[a-f0-9]{64}/giu, "[redacted]"), 32),
      msg: truncate(frame.msg.replace(/[a-f0-9]{64}/giu, "[redacted]"), 512),
    });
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
    const frame = { t: "ping", now: nowSeconds() } as const;
    for (const [socket, session] of this.sessions) {
      if (Date.now() - session.lastSeen >= 45_000 || this.registry.authenticate(session.auth, devices) !== session.id) {
        socket.terminate();
      } else {
        send(socket, frame);
      }
    }
  }
}
