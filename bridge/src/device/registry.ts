import { randomBytes, timingSafeEqual } from "node:crypto";
import { closeSync, fstatSync, openSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { isIP } from "node:net";
import { join } from "node:path";
import { CliError, prepareConfig, writePrivateFile } from "../config.js";
import { record, string } from "../core/protocol.js";

export interface DeviceRecord {
  token?: string;
  pendingToken?: string;
  board?: string;
  host?: string;
}

export const DEVICE_ID = /^pebble-[a-f0-9]{4}$/u;
const DEVICE_TOKEN = /^[a-f0-9]{64}$/u;

function token(value: unknown): string | undefined {
  return typeof value === "string" && DEVICE_TOKEN.test(value) ? value : undefined;
}

export class DeviceRegistry {
  constructor(private readonly dir: string) {}

  read(): Map<string, DeviceRecord> {
    let data: string;
    let fd: number;
    try {
      fd = openSync(join(this.dir, "devices.json"), "r");
    } catch (error) {
      if (record(error).code === "ENOENT") return new Map();
      throw new CliError("Failed to open the device registry");
    }

    try {
      const stat = fstatSync(fd);
      if (!stat.isFile() || stat.uid !== process.getuid?.() || (stat.mode & 0o077) !== 0) {
        throw new CliError("The device registry must be a private file owned by the current user");
      }
      data = readFileSync(fd, "utf8");
    } finally {
      closeSync(fd);
    }

    try {
      const parsed: unknown = JSON.parse(data);
      if (parsed === null || typeof parsed !== "object" || Array.isArray(parsed)) throw new Error();
      const devices = new Map<string, DeviceRecord>();
      for (const [id, value] of Object.entries(record(parsed))) {
        const raw = record(value);
        const active = token(typeof value === "string" ? value : raw.token);
        const pending = token(raw.pendingToken);
        const host = string(raw.host);
        if (!DEVICE_ID.test(id) || (!active && !pending)) throw new Error();
        devices.set(id, {
          token: active, pendingToken: pending, board: string(raw.board) || undefined,
          host: isIP(host) ? host : undefined,
        });
      }
      return devices;
    } catch {
      throw new CliError("The device registry is invalid");
    }
  }

  authenticate(header: string | undefined, devices = this.read()): string | undefined {
    const supplied = header?.match(/^Bearer ([a-f0-9]{64})$/iu)?.[1];
    if (!supplied || !DEVICE_TOKEN.test(supplied)) return;
    const actual = Buffer.from(supplied, "hex");
    for (const [id, device] of devices) {
      for (const expected of [device.token, device.pendingToken]) {
        if (expected && timingSafeEqual(actual, Buffer.from(expected, "hex"))) return id;
      }
    }
  }

  async provisioning<T>(operation: (devices: Map<string, DeviceRecord>, save: () => void) => Promise<T>): Promise<T> {
    prepareConfig(this.dir);
    // Keep registry updates and the provisioning exchange together across CLI processes.
    const lock = join(this.dir, "provision.lock");
    let fd: number;
    try {
      fd = openSync(lock, "wx", 0o600);
    } catch (error) {
      if (record(error).code === "EEXIST") throw new CliError("Another provision command holds the device registry lock");
      throw error;
    }
    try {
      writeFileSync(fd, `${process.pid}\n`);
      const devices = this.read();
      return await operation(devices, () => {
        writePrivateFile(join(this.dir, "devices.json"), JSON.stringify(Object.fromEntries(devices), null, 2) + "\n");
      });
    } finally {
      closeSync(fd);
      rmSync(lock, { force: true });
    }
  }

  newToken(): string {
    return randomBytes(32).toString("hex");
  }
}
