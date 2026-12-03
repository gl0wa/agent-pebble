export const PROTOCOL_VERSION = 1;
export const BRIDGE_VERSION = "0.1.0";
export const DEVICE_PATH = "/device";
export const DEVICE_PORT = 8787;
export const FRAME_BYTES = 16 * 1024;
export const STATE_BYTES = 8 * 1024;

export const PHASES = [
  "queued", "starting", "running", "waiting_approval", "waiting_input", "limited",
  "completed", "failed", "interrupted", "idle",
] as const;
export type Phase = (typeof PHASES)[number];

export interface RequestOption { id: string; label: string }

export interface Task {
  id: string;
  env: string;
  project: string;
  title: string;
  parent?: string;
  phase: Phase;
  provider: string;
  model: string;
  started?: number;
  ended?: number;
  progress?: { done?: number; total?: number; label?: string };
  request?: { id: string; kind: "approval" | "question" | "auth"; summary: string; blocking: boolean; detail?: string; offer?: string; context?: string; options?: RequestOption[] };
  children?: number;
  limit_reset?: number;
}

export interface Quota {
  provider: string;
  label: string;
  status: "ok" | "stale" | "unavailable";
  checked: number;
  windows: { kind: "session" | "weekly" | "monthly" | "other"; label: string; used: number; resets?: number }[];
}

export interface Env {
  id: string;
  name: string;
  kind: string;
  online: boolean;
}

export interface StateFrame {
  t: "state";
  seq: number;
  tasks: Task[];
  quotas: Quota[];
  envs: Env[];
}

export const NOTICE_KINDS = ["completed", "failed", "needs_approval", "needs_input", "limited", "info"] as const;

export interface Notice {
  t: "notify";
  id: string;
  task: string;
  level: "info" | "attention" | "error";
  kind: (typeof NOTICE_KINDS)[number];
  title: string;
  text: string;
  at: number;
}

export interface DeviceSettings {
  sound: boolean;
  volume: number;
  quiet_start: number;
  quiet_end: number;
  brightness: number;
  dim_s: number;
  off_s: number;
  ambient: boolean;
  pickup_wake: boolean;
}

export interface DeviceResponse { task: string; request: string; option: string; offer?: string }
export type RespondError = "disabled" | "expired" | "invalid option" | "rate limited" | "already answered" | "dispatch failed";

export const VOICE_INTENTS = ["reply", "answer", "status", "new"] as const;
export type VoiceIntent = (typeof VOICE_INTENTS)[number];
export type VoiceMode = VoiceIntent | "auto";
export interface VoiceCapabilities { stt: true; tts: boolean; actions: readonly VoiceIntent[] }
export interface VoiceProject { id: string; name: string }
export type VoiceFrame =
  | { t: "voice.transcript"; id: string; text: string; intent: VoiceIntent;
      target?: { task: string; title: string }; offer?: string; actions: RequestOption[]; projects?: VoiceProject[]; mode?: string }
  | { t: "voice.reply"; id: string; text: string; mode?: string }
  | { t: "voice.result"; id: string; ok: true; text: string }
  | { t: "voice.result"; id: string; ok: false; error: string }
  | { t: "audio.start"; id: string; rate: 16000 }
  | { t: "audio.end"; id: string };

export type BridgeFrame =
  | { t: "hello"; v: 1; bridge: string; bridge_id?: string; now: number; utc_offset: number; envs: Env[]; voice?: VoiceCapabilities }
  | StateFrame
  | { t: "task"; seq: number; task: Task }
  | { t: "task.del"; seq: number; id: string }
  | { t: "quota"; quota: Quota }
  | Notice
  | { t: "ping"; now: number; utc_offset: number }
  | { t: "settings"; values: Partial<DeviceSettings> }
  | { t: "respond.result"; request: string; ok: true }
  | { t: "respond.result"; request: string; ok: false; error: RespondError }
  | VoiceFrame;

export function nowSeconds(): number {
  return Math.floor(Date.now() / 1000);
}

export function clockFields(): { now: number; utc_offset: number } {
  const date = new Date();
  return { now: Math.floor(date.getTime() / 1000), utc_offset: -date.getTimezoneOffset() || 0 };
}

export function jsonBytes(value: unknown): number {
  return Buffer.byteLength(JSON.stringify(value));
}

export function record(value: unknown): Record<string, unknown> {
  return value !== null && typeof value === "object" && !Array.isArray(value)
    ? value as Record<string, unknown>
    : {};
}

export function string(value: unknown, fallback = ""): string {
  return typeof value === "string" ? value : fallback;
}

export function array(value: unknown): unknown[] {
  return Array.isArray(value) ? value as unknown[] : [];
}

export function integer(value: unknown): number | undefined {
  return typeof value === "number" && Number.isSafeInteger(value) && value >= 0 ? value : undefined;
}
