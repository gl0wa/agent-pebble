import { randomBytes, timingSafeEqual } from "node:crypto";
import { rmSync } from "node:fs";
import { isIP } from "node:net";
import { join } from "node:path";
import { CliError, prepareConfig, readPrivateContents, withPrivateFile, writePrivateFile } from "../config.js";
import { record } from "../core/protocol.js";

export const DEVICE_GRANTS = ["display", "respond", "voice"] as const;
export type DeviceGrant = typeof DEVICE_GRANTS[number];
export const V2_ID = /^[a-f0-9]{32}$/u;
export const LEGACY_ID = /^pebble-[a-f0-9]{4}$/u;
export const DEVICE_ID = /^(?:[a-f0-9]{32}|pebble-[a-f0-9]{4})$/u;
export const KEY = /^[a-f0-9]{64}$/u;
const REGISTRY_BYTES = 1024 * 1024;

export interface DeviceKeys {
  generation: number;
  k_link: string;
  k_admin: string;
}

export interface EnrolledDevice extends DeviceKeys {
  device_id: string;
  label: string;
  board: string;
  grants: DeviceGrant[];
}

export interface LegacyDevice {
  legacy: true;
  device_id: string;
  label: string;
  board: string;
  grants: [];
  token: string;
  host?: string;
}

export interface PendingDevice extends EnrolledDevice {
  console: string;
  fingerprint: string;
  previous?: string;
}

export type DeviceRecord = EnrolledDevice | LegacyDevice;
export interface RegistrySnapshot {
  bridge_id: string;
  devices: Map<string, DeviceRecord>;
  pending: Map<string, PendingDevice>;
}

export function hex(bytes: number): string { return randomBytes(bytes).toString("hex"); }

export function generation(value: unknown): value is number {
  return typeof value === "number" && Number.isInteger(value) && value > 0 && value <= 0xffffffff;
}

function matches(value: unknown, pattern: RegExp): value is string {
  return typeof value === "string" && pattern.test(value);
}

function metadata(value: unknown, limit: number): value is string {
  return typeof value === "string" && Buffer.byteLength(value) <= limit && !/[\x00-\x1f\x7f]/u.test(value);
}

function enrolled(value: unknown): EnrolledDevice {
  const { device_id, label, board, generation: gen, k_link, k_admin, grants } = record(value);
  if (!matches(device_id, V2_ID) || !metadata(label, 64) || !label || !metadata(board, 32) || !board ||
      !generation(gen) || !matches(k_link, KEY) || !matches(k_admin, KEY) || k_link === k_admin ||
      !Array.isArray(grants) || !grants.includes("display") || grants.some((grant) => !DEVICE_GRANTS.includes(grant)) ||
      new Set(grants).size !== grants.length) throw new Error();
  return { device_id, label, board, generation: gen, k_link, k_admin, grants };
}

function legacy(id: string, token: unknown, board: unknown, host: unknown): LegacyDevice {
  if (!LEGACY_ID.test(id) || !matches(token, KEY)) throw new Error();
  return { legacy: true, device_id: id, label: id, board: metadata(board, 32) ? board : "", grants: [], token,
    host: typeof host === "string" && isIP(host) ? host : undefined };
}

function decode(data: string): { snapshot: RegistrySnapshot; migrated: boolean } {
  const value: unknown = JSON.parse(data);
  if (!value || typeof value !== "object" || Array.isArray(value)) throw new Error();
  const raw = record(value);
  const devices = new Map<string, DeviceRecord>();
  const pending = new Map<string, PendingDevice>();
  const legacyTokens = new Set<string>();
  if (raw.version === undefined) {
    for (const [id, entry] of Object.entries(raw)) {
      const { token, pendingToken, board, host } = record(entry);
      if (typeof entry !== "string" && token === undefined && matches(pendingToken, KEY) && LEGACY_ID.test(id)) continue;
      const device = legacy(id, typeof entry === "string" ? entry : token, board, host);
      if (legacyTokens.has(device.token)) throw new Error();
      legacyTokens.add(device.token);
      devices.set(id, device);
    }
    return { snapshot: { bridge_id: "", devices, pending }, migrated: true };
  }
  if (raw.version !== 2 || !matches(raw.bridge_id, V2_ID) || !Array.isArray(raw.devices) ||
      !Array.isArray(raw.pending)) throw new Error();
  for (const value of raw.devices) {
    const entry = record(value);
    const device = entry.legacy === true
      ? legacy(typeof entry.device_id === "string" ? entry.device_id : "", entry.token, entry.board, entry.host) : enrolled(value);
    if (devices.has(device.device_id)) throw new Error();
    if ("legacy" in device) {
      if (!Array.isArray(entry.grants) || entry.grants.length || legacyTokens.has(device.token)) throw new Error();
      legacyTokens.add(device.token);
    }
    devices.set(device.device_id, device);
  }
  const consoles = new Set<string>();
  for (const value of raw.pending) {
    const entry = enrolled(value);
    const { console, fingerprint, previous } = record(value);
    const active = devices.get(entry.device_id);
    if (!matches(console, KEY) || !matches(fingerprint, KEY) ||
        (previous !== undefined && !matches(previous, LEGACY_ID)) ||
        pending.has(entry.device_id) || consoles.has(console) ||
        (active && ("legacy" in active || entry.generation <= active.generation))) throw new Error();
    consoles.add(console);
    pending.set(entry.device_id, { ...entry, console, fingerprint, previous });
  }
  return { snapshot: { bridge_id: raw.bridge_id, devices, pending }, migrated: false };
}

export type RegistryView = Readonly<{
  bridge_id: string;
  devices: ReadonlyMap<string, DeviceRecord>;
  pending: ReadonlyMap<string, PendingDevice>;
}>;

export type Principal = { id: string; generation: number; key: string } | { id: string; token: string };

export class DeviceRegistry {
  private cache?: { stamp: string; loaded: ReturnType<typeof decode> };

  constructor(private readonly dir: string) {}

  private load(): ReturnType<typeof decode> {
    try {
      return withPrivateFile(join(this.dir, "devices.json"), REGISTRY_BYTES, (fd, stat) => {
        // The open descriptor identifies the exact file being validated, including after rename.
        const stamp = [stat.dev, stat.ino, stat.size, stat.mtimeNs, stat.ctimeNs].join("/");
        if (this.cache?.stamp === stamp) return this.cache.loaded;
        const data = readPrivateContents(fd, Number(stat.size));
        try {
          const loaded = decode(data);
          this.cache = { stamp, loaded };
          return loaded;
        } catch {
          throw new CliError("The device registry is invalid");
        }
      });
    } catch (error) {
      this.cache = undefined;
      if (record(error).code === "ENOENT") return decode("{}");
      if (error instanceof CliError && error.message === "The device registry is invalid") throw error;
      throw new CliError("The device registry must be a private 0600 file owned by the current user");
    }
  }

  snapshot(): RegistryView { return this.load().snapshot; }

  read(): ReadonlyMap<string, DeviceRecord> { return this.snapshot().devices; }

  ensureV2(): RegistryView {
    const loaded = this.load();
    return loaded.migrated ? this.update((snapshot) => snapshot) : loaded.snapshot;
  }

  update<T>(change: (snapshot: RegistrySnapshot) => T): T {
    prepareConfig(this.dir);
    const lock = join(this.dir, "devices.lock");
    try {
      writePrivateFile(lock, "", false);
    } catch (error) {
      if (record(error).code === "EEXIST") throw new CliError("Another command is updating the device registry");
      throw error;
    }
    try {
      const snapshot = structuredClone(this.load().snapshot);
      snapshot.bridge_id ||= hex(16);
      const result = change(snapshot);
      const data = JSON.stringify({ version: 2, bridge_id: snapshot.bridge_id,
        devices: [...snapshot.devices.values()], pending: [...snapshot.pending.values()] }, null, 2) + "\n";
      if (Buffer.byteLength(data) > REGISTRY_BYTES) throw new CliError("The device registry is too large");
      decode(data);
      writePrivateFile(join(this.dir, "devices.json"), data);
      return result;
    } finally {
      rmSync(lock);
    }
  }

  authenticateLegacy(header: string | undefined, allowlist: ReadonlySet<string>): Principal | undefined {
    const supplied = header?.match(/^Bearer ([a-f0-9]{64})$/u)?.[1];
    if (!supplied) return;
    const actual = Buffer.from(supplied, "hex");
    for (const [id, device] of this.read()) {
      if ("legacy" in device && allowlist.has(id) && timingSafeEqual(actual, Buffer.from(device.token, "hex"))) {
        return { id, token: supplied };
      }
    }
  }

  authorize(principal: Principal, snapshot: RegistryView = this.snapshot()): DeviceRecord | undefined {
    const entry = snapshot.devices.get(principal.id);
    if (!entry) return;
    if ("token" in principal) {
      if ("legacy" in entry && entry.token === principal.token) return entry;
    } else if (!("legacy" in entry) && entry.generation === principal.generation && entry.k_link === principal.key) {
      return entry;
    }
  }

  rename(id: string, label: string): void {
    if (!metadata(label, 64) || !label.trim()) throw new CliError("Device label must be 1 to 64 bytes without control characters");
    this.update(({ devices, pending }) => {
      const device = devices.get(id);
      if (!device || "legacy" in device) throw new CliError("Enroll the device over USB before renaming it");
      device.label = label;
      const replacement = pending.get(id);
      if (replacement) replacement.label = label;
    });
  }

  revoke(id: string): void {
    this.update(({ devices, pending }) => {
      if (!devices.delete(id)) throw new CliError("Device is not registered");
      for (const [key, entry] of pending) {
        if (key === id || entry.previous === id) pending.delete(key);
      }
    });
  }

  setGrant(id: string, grant: Exclude<DeviceGrant, "display">, enabled: boolean): DeviceGrant[] {
    return this.update(({ devices }) => {
      const device = devices.get(id);
      if (!device || "legacy" in device) throw new CliError("Enroll the device over USB before changing its grants");
      const grants = new Set(device.grants);
      if (enabled) grants.add(grant);
      else grants.delete(grant);
      device.grants = [...grants];
      return device.grants;
    });
  }
}
