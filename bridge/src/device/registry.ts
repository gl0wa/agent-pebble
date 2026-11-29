import { randomBytes, timingSafeEqual } from "node:crypto";
import { closeSync, fstatSync, openSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { isIP } from "node:net";
import { join } from "node:path";
import { CliError, prepareConfig, writePrivateFile } from "../config.js";
import { readConfig } from "../core/config.js";
import { record, string } from "../core/protocol.js";

export const DEVICE_GRANTS = ["display", "respond", "voice"] as const;
export type DeviceGrant = typeof DEVICE_GRANTS[number];

export interface DeviceRecord {
  token?: string;
  pendingToken?: string;
  board?: string;
  host?: string;
  grants?: DeviceGrant[];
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
        const grants = raw.grants;
        if (grants !== undefined && (!Array.isArray(grants) || !grants.includes("display") ||
            grants.some((grant) => !DEVICE_GRANTS.includes(grant)))) throw new Error();
        devices.set(id, {
          token: active, pendingToken: pending, board: string(raw.board) || undefined,
          host: isIP(host) ? host : undefined,
          grants: grants && [...new Set<DeviceGrant>(grants)],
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

  hasGrant(id: string, header: string, grant: DeviceGrant): boolean {
    const devices = this.read();
    return this.authenticate(header, devices) === id && devices.get(id)?.grants?.includes(grant) === true;
  }

  async migrateGrants(): Promise<void> {
    if ([...this.read().values()].some(({ grants }) => grants === undefined)) {
      await this.provisioning(async () => {});
    }
  }

  async setGrant(id: string, grant: Exclude<DeviceGrant, "display">, enabled: boolean): Promise<DeviceGrant[]> {
    return this.provisioning(async (devices, save) => {
      const device = devices.get(id);
      if (!device) throw new CliError("Device was not found in the registry");
      const grants = new Set<DeviceGrant>(device.grants ?? ["display"]);
      if (enabled) grants.add(grant);
      else grants.delete(grant);
      device.grants = [...grants];
      save();
      return device.grants;
    });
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
      const save = () => {
        writePrivateFile(join(this.dir, "devices.json"), JSON.stringify(Object.fromEntries(devices), null, 2) + "\n");
      };
      const legacy = [...devices.values()].filter(({ grants }) => grants === undefined);
      if (legacy.length) {
        const { respond } = readConfig(this.dir);
        for (const device of legacy) device.grants = respond.enabled && device.token ? ["display", "respond"] : ["display"];
        save();
      }
      return await operation(devices, save);
    } finally {
      closeSync(fd);
      rmSync(lock, { force: true });
    }
  }

  newToken(): string {
    return randomBytes(32).toString("hex");
  }
}
