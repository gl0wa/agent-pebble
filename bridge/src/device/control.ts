import { lstatSync, unlinkSync } from "node:fs";
import { createConnection, createServer } from "node:net";
import type { Socket } from "node:net";
import { join } from "node:path";
import { CliError, prepareConfig } from "../config.js";
import { integer, record, string } from "../core/protocol.js";
import { briefEnabled, prepareBrief } from "../core/brief.js";
import type { StateStore } from "../core/state.js";
import { DEVICE_ID } from "./registry.js";
import { LOG_LEVELS } from "./server.js";
import type { DeviceLog, DeviceServer } from "./server.js";

function controlPath(dir: string): string {
  return join(dir, "bridge.sock");
}

export class LocalControl {
  private readonly connections = new Set<Socket>();
  private readonly server = createServer((socket) => this.accept(socket));

  constructor(
    private readonly dir: string,
    private readonly state: StateStore,
    private readonly devices: DeviceServer,
  ) {}

  async start(): Promise<void> {
    prepareConfig(this.dir);
    const path = controlPath(this.dir);
    const listen = () => new Promise<void>((resolve, reject) => {
      this.server.once("error", reject);
      this.server.listen(path, () => {
        this.server.off("error", reject);
        resolve();
      });
    });
    try {
      await listen();
    } catch (error) {
      if (record(error).code !== "EADDRINUSE") throw error;
      const initial = lstatSync(path);
      if (!initial.isSocket()) throw new CliError("A file already occupies the bridge control socket path");
      const result = await new Promise<string>((resolve) => {
        const probe = createConnection(path);
        probe.setTimeout(1000, () => probe.destroy());
        probe.once("connect", () => probe.destroy());
        probe.once("error", (error) => resolve(String(record(error).code ?? "")));
        probe.once("close", () => resolve(""));
      });
      if (result !== "ECONNREFUSED" || lstatSync(path).ino !== initial.ino) {
        throw new CliError("A bridge is already running for this config directory");
      }
      unlinkSync(path);
      await listen();
    }
  }

  async close(): Promise<void> {
    for (const socket of this.connections) socket.destroy();
    if (this.server.listening) await new Promise<void>((resolve) => this.server.close(() => resolve()));
  }

  private accept(socket: Socket): void {
    this.connections.add(socket);
    socket.setEncoding("utf8");
    socket.on("error", () => socket.destroy());
    socket.on("close", () => this.connections.delete(socket));
    socket.setTimeout(2000, () => socket.destroy());
    let input = "";
    const onData = (part: string) => {
      input += part;
      if (input.length > 1024) {
        socket.destroy();
        return;
      }
      const newline = input.indexOf("\n");
      if (newline === -1) return;
      socket.off("data", onData);
      try {
        const request = record(JSON.parse(input.slice(0, newline)));
        if (request.command === "state") this.reply(socket, { value: this.state.current });
        else if (request.command === "brief") this.reply(socket, { value: {
          enabled: briefEnabled(this.dir), ...prepareBrief(this.state, Math.floor(Date.now() / 1000)),
        } });
        else if (request.command === "devices") this.reply(socket, { value: this.devices.devices() });
        else if (request.command === "logs" && typeof request.device === "string" && DEVICE_ID.test(request.device)) {
          this.followLogs(socket, request.device, request);
        } else this.reply(socket, { error: "Unknown bridge control request" });
      } catch {
        this.reply(socket, { error: "Bridge control request failed" });
      }
    };
    socket.on("data", onData);
  }

  private reply(socket: Socket, payload: object): void {
    socket.end(JSON.stringify(payload) + "\n");
  }

  private followLogs(socket: Socket, device: string, request: Record<string, unknown>): void {
    if (!this.devices.devices().some((entry) => entry.id === device)) {
      this.reply(socket, { error: "Device is not registered with this bridge" });
      return;
    }
    const since = integer(request.since);
    const level = request.level === undefined ? 0 : LOG_LEVELS.indexOf(string(request.level));
    const tag = typeof request.tag === "string" ? request.tag : undefined;
    if (level < 0 || (request.since !== undefined && since === undefined)) {
      this.reply(socket, { error: "Invalid log filter" });
      return;
    }
    socket.setTimeout(0);
    const listener = (id: string, line: DeviceLog) => {
      if (device !== id || LOG_LEVELS.indexOf(line.lvl) < level || (tag !== undefined && tag !== line.tag)) return;
      if (socket.destroyed) return;
      if (socket.writableLength > 1024 * 1024) socket.destroy();
      else socket.write(JSON.stringify({ value: line }) + "\n");
    };
    this.devices.logs.on("log", listener);
    socket.once("close", () => this.devices.logs.off("log", listener));
    if (since !== undefined) for (const line of this.devices.replayLogs(device, since)) listener(device, line);
  }
}

export class BridgeUnavailable extends CliError {}

export async function* controlRequest(dir: string, request: object, signal?: AbortSignal): AsyncGenerator<unknown> {
  const socket = createConnection({ path: controlPath(dir), signal });
  try {
    await new Promise<void>((resolve, reject) => {
      socket.once("error", reject);
      socket.once("connect", resolve);
    });
    socket.write(JSON.stringify(request) + "\n");
    let data = "";
    for await (const chunk of socket.setEncoding("utf8")) {
      data += String(chunk);
      let newline: number;
      while ((newline = data.indexOf("\n")) !== -1) {
        const line = record(JSON.parse(data.slice(0, newline)));
        data = data.slice(newline + 1);
        if (typeof line.error === "string") throw new CliError(line.error);
        yield line.value;
      }
    }
  } catch (error) {
    if (signal?.aborted) return;
    if (["ENOENT", "ECONNREFUSED"].includes(String(record(error).code))) {
      throw new BridgeUnavailable("No bridge is running. Start one with pebble run.");
    }
    throw error;
  } finally {
    socket.destroy();
  }
}
