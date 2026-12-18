import { basename, isAbsolute, normalize } from "node:path";
import { truncate } from "../../core/limits.js";
import { opaqueId } from "../../core/notifications.js";
import { record } from "../../core/protocol.js";

export const SOURCES = {
  claude: { id: "claude-cli", name: "Claude Code" },
  muse: { id: "muse-cli", name: "Muse Code" },
  codex: { id: "codex-cli", name: "Codex CLI" },
} as const;
export type StandaloneProvider = keyof typeof SOURCES;
export type Provider = keyof typeof HOOK_EVENTS;
export const PROVIDERS = ["claude", "codex", "muse"] as const;

const COMMON_EVENTS = ["SessionStart", "UserPromptSubmit", "PreToolUse", "PostToolUse", "Stop",
  "SubagentStart", "SubagentStop", "SessionEnd"] as const;
export const HOOK_EVENTS = {
  claude: [...COMMON_EVENTS, "Notification", "PostToolUseFailure", "StopFailure", "PostModelSwitch"],
  codex: [...COMMON_EVENTS, "PermissionRequest", "Interrupt"],
} as const;
export const CLAUDE_NOTIFICATIONS = "permission_prompt|idle_prompt";

const KINDS = ["start", "prompt", "tool", "tool_done", "approval", "idle", "complete", "fail",
  "interrupt", "child_start", "child_stop", "end", "model"] as const;
type EventKind = typeof KINDS[number];

export interface HookEvent {
  provider: StandaloneProvider;
  kind: EventKind;
  at: number;
  session: string;
  project: string;
  t3: boolean;
  model?: string;
  turn?: string;
  child?: string;
  compact?: true;
}

export function isProvider(value: unknown): value is Provider {
  return typeof value === "string" && Object.hasOwn(HOOK_EVENTS, value);
}

const ID = /^h_[a-f0-9]{22}$/u;
const RAW_ID = /^[A-Za-z0-9_.:-]{1,160}$/u;
const MODEL = /^[A-Za-z0-9][A-Za-z0-9_.:-]{0,95}$/u;
const PROJECT = /^[^\\/\p{Cc}\p{Cf}]+$/u;
const KEYS = ["provider", "kind", "at", "session", "project", "t3", "model", "turn", "child", "compact"];

export function parseEvent(value: unknown): HookEvent | undefined {
  const event = record(value);
  const { provider, kind, at, session, project, t3, model, turn, child, compact } = event;
  if (Object.keys(event).some((key) => !KEYS.includes(key)) || (!isProvider(provider) && provider !== "muse") ||
      !KINDS.includes(kind as EventKind) || typeof at !== "number" || !Number.isFinite(at) || at <= 0 ||
      typeof session !== "string" || !ID.test(session) || typeof t3 !== "boolean" ||
      typeof project !== "string" || !project.trim() || Buffer.byteLength(project) > 32 || !PROJECT.test(project) ||
      (model !== undefined && (typeof model !== "string" || !MODEL.test(model))) ||
      (turn !== undefined && (typeof turn !== "string" || !ID.test(turn))) ||
      (child !== undefined && (typeof child !== "string" || !ID.test(child))) ||
      (child !== undefined && (kind === "start" || kind === "end" || kind === "prompt")) ||
      ((kind === "child_start" || kind === "child_stop") && child === undefined) ||
      (compact !== undefined && (compact !== true || kind !== "start")) ||
      ((kind === "model" || kind === "idle") && provider !== "claude") ||
      (kind === "model" && model === undefined) || (kind === "interrupt" && provider === "claude") ||
      (kind === "fail" && provider === "codex") ||
      (provider === "muse" && (!turn || child || model || !["prompt", "complete", "interrupt", "fail"].includes(String(kind))))) return;
  return event as unknown as HookEvent;
}

export function isT3Hook(provider: Provider, env: NodeJS.ProcessEnv): boolean {
  return Boolean(env.T3CODE_THREAD_ID?.trim()) || (provider === "claude"
    ? env.CLAUDE_CODE_ENTRYPOINT === "t3-code"
    : env.CODEX_INTERNAL_ORIGINATOR_OVERRIDE === "T3 Code");
}

function eventKind(provider: Provider, input: Record<string, unknown>): EventKind | undefined {
  const name = input.hook_event_name;
  if (!(HOOK_EVENTS[provider] as readonly unknown[]).includes(name)) return;
  switch (name) {
    case "SessionStart": return "start";
    case "UserPromptSubmit": return "prompt";
    case "PreToolUse": return "tool";
    case "PostToolUse":
    case "PostToolUseFailure": return "tool_done";
    case "PermissionRequest": return "approval";
    case "Notification":
      if (input.notification_type === "permission_prompt") return "approval";
      if (input.notification_type === "idle_prompt") return "idle";
      return;
    case "Stop": return "complete";
    case "StopFailure": return "fail";
    case "Interrupt": return "interrupt";
    case "SessionEnd": return "end";
    case "SubagentStart": return "child_start";
    case "SubagentStop": return "child_stop";
    case "PostModelSwitch": return "model";
  }
}

export function hashId(input: unknown): string | undefined {
  return typeof input === "string" && RAW_ID.test(input) ? opaqueId("h", input) : undefined;
}

export function projectName(path: unknown, home: string): string {
  if (typeof path !== "string" || !isAbsolute(path)) return "Workspace";
  const name = basename(path).trim().replace(/[\\\p{Cc}\p{Cf}]/gu, " ").trim();
  return name && basename(normalize(home)) !== name ? truncate(name, 32) : "Workspace";
}

export function normaliseHook(provider: Provider, value: unknown, at: number, home: string,
  env: NodeJS.ProcessEnv): HookEvent | undefined {
  const input = record(value);
  const kind = eventKind(provider, input);
  const session = hashId(input.session_id);
  if (!kind || !session) return;

  const model = kind === "model" ? input.to_model : input.model;
  const path = provider === "claude" && env.CLAUDE_PROJECT_DIR ? env.CLAUDE_PROJECT_DIR : input.cwd;
  const child = kind === "start" || kind === "end" || kind === "prompt" ? undefined : hashId(input.agent_id);
  return parseEvent({
    provider, kind, at, session, project: projectName(path, home), t3: isT3Hook(provider, env),
    ...(typeof model === "string" && MODEL.test(model) ? { model } : {}),
    turn: hashId(provider === "claude" ? input.prompt_id : input.turn_id), child,
    ...(kind === "start" && input.source === "compact" ? { compact: true } : {}),
  });
}
