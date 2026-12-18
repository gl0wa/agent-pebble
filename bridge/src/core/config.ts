import { isAbsolute, join } from "node:path";
import { CliError, prepareConfig, readPrivateFile, writePrivateFile } from "../config.js";
import { PROVIDERS, SOURCES } from "../adapters/standalone/events.js";
import { parseT3Url } from "../adapters/t3/rpc.js";
import { SPEAKERS, type Speaker } from "../voice/neural.js";
import { WHISPER_MODELS } from "../voice/whisper.js";
import type { WhisperModel } from "../voice/whisper.js";
import { DEVICE_PORT, integer, NOTICE_KINDS, record } from "./protocol.js";
import type { DeviceSettings, Notice } from "./protocol.js";

export interface EnvironmentConfig {
  id: string;
  name: string;
  kind: "t3";
  url?: string;
  tokenFile?: string;
}

export interface AdaptersConfig {
  claude: boolean;
  codex: boolean;
  muse: boolean;
  t3Linked: boolean;
  port: number;
  idleSeconds: number;
  expireSeconds: number;
  dedupT3: boolean;
}

export interface BridgeConfig {
  environments: EnvironmentConfig[];
  adapters: AdaptersConfig;
  quotas: { codexAppServer?: boolean };
  device: Omit<DeviceSettings, "quiet_start" | "quiet_end"> & { quiet_start: string; quiet_end: string };
  notifications: Notice["kind"][];
  respond: { enabled: boolean };
  voice: { enabled: boolean; model: WhisperModel; language: string; speaker: Speaker; museFallback: "off" | "codex" };
}

export const DEFAULT_ENVIRONMENT: EnvironmentConfig = { id: "t3", name: "T3 Code", kind: "t3" };
const DEFAULT_ADAPTERS: AdaptersConfig = {
  claude: false, codex: false, muse: false, t3Linked: false, port: 8789, idleSeconds: 120, expireSeconds: 3600, dedupT3: true,
};
const DEFAULT_DEVICE: BridgeConfig["device"] = {
  sound: true, volume: 60, quiet_start: "00:00", quiet_end: "00:00",
  brightness: 80, dim_s: 300, off_s: 1800, ambient: false, pickup_wake: true,
};

function invalid(field: string): never {
  throw new CliError(`Invalid configuration field: ${field}`);
}

function object(value: unknown, keys: readonly string[], field: string): Record<string, unknown> {
  if (value === undefined) return {};
  if (value === null || typeof value !== "object" || Array.isArray(value) ||
      Object.keys(value).some((key) => !keys.includes(key))) invalid(field);
  return record(value);
}

const ID = /^[a-zA-Z0-9][a-zA-Z0-9_-]{0,15}$/u;
const CLOCK = /^(?:[01][0-9]|2[0-3]):[0-5][0-9]$/u;

export function validateConfig(value: unknown): BridgeConfig {
  const raw = object(value, ["environments", "adapters", "quotas", "device", "notifications", "respond", "voice"], "config");
  const listed = raw.environments === undefined ? [DEFAULT_ENVIRONMENT] : raw.environments;
  if (!Array.isArray(listed) || listed.length > 8) invalid("environments");
  const ids = new Set<string>();
  let hasLocal = false;
  const environments = listed.map((entry): EnvironmentConfig => {
    const { id, name, kind, url, tokenFile } = object(entry, ["id", "name", "kind", "url", "tokenFile"], "environments");
    if (typeof id !== "string" || !ID.test(id) || ids.has(id)) invalid("environments.id");
    ids.add(id);
    if (typeof name !== "string" || !name.trim() || Buffer.byteLength(name) > 32 ||
      /[\u0000-\u001f\u007f-\u009f]/u.test(name)) invalid("environments.name");
    if (kind !== "t3") invalid("environments.kind");
    if (url !== undefined) {
      if (typeof url !== "string" || !url || /[\s?#]/u.test(url)) invalid("environments.url");
      try { parseT3Url(url); } catch { invalid("environments.url"); }
    } else {
      if (hasLocal) invalid("environments (only one may use local discovery)");
      hasLocal = true;
    }
    if (tokenFile !== undefined && (typeof tokenFile !== "string" || !isAbsolute(tokenFile) ||
      /[\u0000-\u001f\u007f]/u.test(tokenFile))) invalid("environments.tokenFile");
    return { id, name, kind, url, tokenFile };
  });

  const adapters = { ...DEFAULT_ADAPTERS };
  const adapterSettings = object(raw.adapters, Object.keys(adapters), "adapters");
  for (const key of [...PROVIDERS, "t3Linked", "dedupT3"] as const) {
    const value = adapterSettings[key];
    if (value === undefined) continue;
    if (typeof value !== "boolean") invalid(`adapters.${key}`);
    adapters[key] = value;
  }
  for (const key of ["port", "idleSeconds", "expireSeconds"] as const) {
    if (adapterSettings[key] === undefined) continue;
    const value = integer(adapterSettings[key]);
    if (value === undefined || value < (key === "port" ? 0 : 1) || value > (key === "port" ? 65535 : 86400)) {
      invalid(`adapters.${key}`);
    }
    adapters[key] = value;
  }
  if (adapters.port === DEVICE_PORT) invalid("adapters.port (must be separate from the device port)");
  if (adapters.expireSeconds <= adapters.idleSeconds) invalid("adapters.expireSeconds (must exceed idleSeconds)");
  const standalone = PROVIDERS.filter((provider) => adapters[provider]);
  if (environments.length + standalone.length > 8) invalid("adapters (at most eight environments total)");
  if (standalone.some((provider) => ids.has(SOURCES[provider].id))) invalid("environments.id (used by a standalone adapter)");

  const { codexAppServer } = object(raw.quotas, ["codexAppServer"], "quotas");
  if (codexAppServer !== undefined && typeof codexAppServer !== "boolean") invalid("quotas.codexAppServer");

  const device = { ...DEFAULT_DEVICE };
  const settings = object(raw.device, Object.keys(device), "device");
  for (const key of ["sound", "ambient", "pickup_wake"] as const) {
    const value = settings[key];
    if (value === undefined) continue;
    if (typeof value !== "boolean") invalid(`device.${key}`);
    device[key] = value;
  }
  for (const key of ["volume", "brightness", "dim_s", "off_s"] as const) {
    if (settings[key] === undefined) continue;
    const value = integer(settings[key]);
    const minimum = key === "brightness" ? 1 : 0;
    const maximum = key === "volume" || key === "brightness" ? 100 : 65535;
    if (value === undefined || value < minimum || value > maximum) invalid(`device.${key}`);
    device[key] = value;
  }
  for (const key of ["quiet_start", "quiet_end"] as const) {
    const value = settings[key];
    if (value === undefined) continue;
    if (typeof value !== "string" || !CLOCK.test(value)) invalid(`device.${key}`);
    device[key] = value;
  }
  const notifications = raw.notifications === undefined ? [...NOTICE_KINDS] : raw.notifications;
  if (!Array.isArray(notifications) || notifications.some((kind) => !NOTICE_KINDS.includes(kind))) invalid("notifications");
  const { enabled = false } = object(raw.respond, ["enabled"], "respond");
  if (typeof enabled !== "boolean") invalid("respond.enabled");
  const { enabled: voiceEnabled = false, model = "base.en", language = "en", speaker = "system", museFallback = "off" } =
    object(raw.voice, ["enabled", "model", "language", "speaker", "museFallback"], "voice");
  if (museFallback !== "off" && museFallback !== "codex") invalid("voice.museFallback");
  if (!SPEAKERS.some(name => name === speaker)) invalid("voice.speaker");
  if (typeof voiceEnabled !== "boolean") invalid("voice.enabled");
  if (typeof model !== "string" || !Object.hasOwn(WHISPER_MODELS, model)) invalid("voice.model");
  if (typeof language !== "string" || !/^(?:[a-z]{2,3}|auto)$/u.test(language) ||
      (model.endsWith(".en") && language !== "en")) invalid("voice.language");
  return {
    environments, adapters, quotas: { codexAppServer }, device, notifications: [...new Set(notifications)], respond: { enabled },
    voice: { enabled: voiceEnabled, model: model as WhisperModel, language, speaker: speaker as Speaker, museFallback },
  };
}

export function settingsForDevice(device: BridgeConfig["device"]): DeviceSettings {
  const minutes = (time: string) => Number(time.slice(0, 2)) * 60 + Number(time.slice(3));
  return { ...device, quiet_start: minutes(device.quiet_start), quiet_end: minutes(device.quiet_end) };
}

export function configPath(dir: string): string {
  return join(dir, "config.json");
}

export function readConfig(dir: string): BridgeConfig {
  let json: string;
  try {
    json = readPrivateFile(configPath(dir), 64 * 1024);
  } catch (error) {
    if (record(error).code === "ENOENT") return validateConfig({});
    throw new CliError("Could not read config.json");
  }
  let value: unknown;
  try {
    value = JSON.parse(json);
  } catch {
    throw new CliError("config.json must contain valid JSON");
  }
  return validateConfig(value);
}

export function saveConfig(dir: string, config: unknown): void {
  const value = validateConfig(config);
  prepareConfig(dir);
  writePrivateFile(configPath(dir), JSON.stringify(value, null, 2) + "\n");
}
