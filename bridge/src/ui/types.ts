import type { Provider } from "../adapters/standalone/events.js";
import type { BridgeConfig } from "../core/config.js";
import type { Env, Quota } from "../core/protocol.js";
import type { DeviceStatus } from "../device/server.js";

export interface Settings {
  device: BridgeConfig["device"];
  respond: boolean;
  voice: BridgeConfig["voice"] & { ready: boolean; whisperInstalled: boolean };
  adapters: Record<Provider, { enabled: boolean; hooks: "installed" | "absent" | "unavailable" }>;
  linkedImport: boolean;
  codexAppServer: boolean | null;
  codexAvailable: boolean;
  signingKey: boolean;
}

export interface Environment extends Env {
  configured: boolean;
  origin?: string;
  readCredential?: boolean;
  operateCredential?: boolean;
}

export interface Device extends Pick<DeviceStatus, "id" | "label" | "connected" | "board" | "fw" | "grants" | "lastSeen"> {
  legacy: boolean;
  linkKey: boolean;
  adminKey: boolean;
  legacyToken: boolean;
  battery?: number;
  charging?: boolean;
  rssi?: number;
}

export interface Overview {
  online: boolean;
  environments: Environment[];
  devices: Device[];
  quotas: Quota[];
}

export interface Crash {
  id: string;
  device: string;
  at: number;
  reason: string;
  fw: string;
  task: string;
  pc: string;
  bt: string[];
}

export type Progress = { percent: number } | { ok: true } | { error: string };
