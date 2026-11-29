import type { TaskObservation } from "../adapter.js";
import { opaqueId } from "../../core/notifications.js";
import { array, record, string } from "../../core/protocol.js";
import type { Phase, Quota, Task } from "../../core/protocol.js";

/** Display-only subset of OrchestrationV2ThreadShell. */
export interface ThreadShell {
  id: string;
  projectId: string;
  title: string;
  providerInstanceId: string;
  model: string;
  status: string;
  activityRunStatus?: string;
  latestRunId?: string;
  activeRunId?: string;
  latestRunStartedAt?: number;
  latestRunRequestedAt?: number;
  activityRunStartedAt?: number;
  latestRunCompletedAt?: number;
  updatedAt: number;
  snoozedAt?: number;
  snoozedUntil?: number;
  usageLimitResetAt?: number;
  lastErrorClass?: string;
  stopRequested: boolean;
  backgroundWake: boolean;
  creationSource?: string;
  pendingGuestMessageCount: number;
  request?: { id: string; kind: string; blocking: boolean; userOnly: boolean };
  parentId?: string;
  child: boolean;
  delegatedFrom?: { environmentId: string; threadId: string };
  background: { kind: string; awaited: boolean; taskId: string; childThreadId?: string }[];
}

export function epochSeconds(value: unknown): number | undefined {
  if (typeof value !== "string") return undefined;
  const ms = Date.parse(value);
  return Number.isFinite(ms) && ms >= 0 ? Math.floor(ms / 1000) : undefined;
}

function optionalString(value: unknown): string | undefined {
  return string(value) || undefined;
}

export function readThread(value: unknown): ThreadShell | undefined {
  const raw = record(value);
  const id = optionalString(raw.id);
  if (!id || raw.archivedAt || raw.deletedAt) return;
  const model = record(raw.modelSelection);
  const lineage = record(raw.lineage);
  const delegated = record(raw.delegatedFrom);
  const request = record(raw.pendingRuntimeRequest);
  const requestId = optionalString(request.id);
  const requestKind = optionalString(request.kind);
  const delegatedEnvironment = optionalString(delegated.environmentId);
  const delegatedThread = optionalString(delegated.threadId);
  const child = lineage.relationshipToParent === "subagent" || lineage.sideChat === true ||
    lineage.workflowStep === true || Boolean(delegatedThread);
  return {
    id,
    projectId: string(raw.projectId),
    title: string(raw.title, "Untitled"),
    providerInstanceId: string(model.instanceId) || string(raw.providerInstanceId) || string(model.provider),
    model: string(model.model),
    status: string(raw.status),
    activityRunStatus: optionalString(raw.activityRunStatus),
    latestRunId: optionalString(raw.latestRunId),
    activeRunId: optionalString(raw.activeRunId),
    latestRunStartedAt: epochSeconds(raw.latestRunStartedAt),
    latestRunRequestedAt: epochSeconds(raw.latestRunRequestedAt),
    activityRunStartedAt: epochSeconds(raw.activityRunStartedAt),
    latestRunCompletedAt: epochSeconds(raw.latestRunCompletedAt),
    updatedAt: epochSeconds(raw.updatedAt) ?? 0,
    snoozedAt: epochSeconds(raw.snoozedAt),
    snoozedUntil: epochSeconds(raw.snoozedUntil),
    usageLimitResetAt: epochSeconds(raw.usageLimitResetAt),
    lastErrorClass: optionalString(raw.lastErrorClass),
    stopRequested: raw.latestRunStopRequested === true,
    backgroundWake: raw.latestRunBackgroundWake === true,
    creationSource: optionalString(raw.creationSource),
    pendingGuestMessageCount: typeof raw.pendingGuestMessageCount === "number" ? raw.pendingGuestMessageCount : 0,
    request: requestId && requestKind
      ? { id: requestId, kind: requestKind, blocking: request.blocking !== false, userOnly: request.userOnly === true }
      : undefined,
    parentId: child ? optionalString(lineage.parentThreadId) : undefined,
    child,
    delegatedFrom: delegatedEnvironment && delegatedThread
      ? { environmentId: delegatedEnvironment, threadId: delegatedThread }
      : undefined,
    background: array(raw.pendingBackgroundTasks).map((value) => {
      const item = record(value);
      return {
        kind: string(item.kind),
        awaited: item.awaited === true,
        taskId: string(item.taskId),
        childThreadId: optionalString(item.childThreadId),
      };
    }),
  };
}

function requestKind(request: NonNullable<ThreadShell["request"]>): NonNullable<Task["request"]>["kind"] {
  if (request.kind === "auth_refresh") return "auth";
  return request.kind === "user_input" ? "question" : "approval";
}

// Phase precedence adapted from t3code packages/shared/src/agentAwareness.ts and
// apps/web/src/components/Sidebar.logic.ts, commit ca81b7b97a1c4b91e5ac25768d0f6629f37732fd (MIT).
export function resolvePhase(thread: ThreadShell, childRequest?: ThreadShell["request"]): Phase {
  const request = thread.request ?? childRequest;
  if (request) return requestKind(request) === "approval" ? "waiting_approval" : "waiting_input";
  if (thread.pendingGuestMessageCount > 0) return "waiting_input";
  switch (thread.activityRunStatus ?? thread.status) {
    case "queued": return "queued";
    case "preparing":
    case "starting": return "starting";
    case "running":
    case "waiting": return "running";
    case "completed":
      if (thread.stopRequested) return "interrupted";
      return thread.background.some(({ kind, awaited, taskId }) =>
        awaited || kind === "subagent" || kind === "background_task" ||
        (thread.backgroundWake && kind === "monitor" && !taskId.startsWith("pull-request-watch:")),
      ) ? "running" : "completed";
    case "failed": return thread.lastErrorClass === "usage_limit" ? "limited" : "failed";
    case "interrupted":
    case "cancelled":
    case "rolled_back": return "interrupted";
    default: return "idle";
  }
}

const providerNames: Record<string, string> = {
  claude: "Claude", codex: "Codex", opencode: "OpenCode", antigravity: "Antigravity", muse: "Muse",
};

export interface ProviderUsage {
  instance: string;
  driver: string;
  quota?: Quota;
}

// T3 driver kinds → stable protocol provider ids (docs/protocol.md: lowercase, drives icon/colour).
const driverAliases: Record<string, string> = { claudeagent: "claude", claudecode: "claude" };

export function providerId(driver: string): string {
  const id = driver.toLowerCase();
  return driverAliases[id] ?? id;
}

export function readProvider(value: unknown): ProviderUsage | undefined {
  const provider = record(value);
  const driver = providerId(string(provider.driver));
  const instance = string(provider.instanceId);
  if (!driver || !instance) return;
  const usage = record(provider.usageLimits);
  const checked = epochSeconds(usage.checkedAt);
  if (checked === undefined) return { instance, driver };
  const windows: Quota["windows"] = array(usage.windows).flatMap((value) => {
    const window = record(value);
    if (typeof window.usedPercent !== "number" || !Number.isFinite(window.usedPercent)) return [];
    const kind = window.kind === "session" || window.kind === "weekly" || window.kind === "monthly"
      ? window.kind
      : "other";
    return [{ kind, label: string(window.label), used: window.usedPercent, resets: epochSeconds(window.resetsAt) }];
  });
  const reason = record(usage.unavailable).reason;
  const label = providerNames[driver] ?? (driver[0]?.toUpperCase() ?? "") + driver.slice(1);
  const status = reason === "unsupported" || !windows.length ? "unavailable" : reason === "probeFailed" ? "stale" : "ok";
  return { instance, driver, quota: { provider: driver, label, status, checked, windows: status === "unavailable" ? [] : windows } };
}

function modelLabel(model: string): string {
  const label = model.split("/").at(-1) ?? model;
  const claude = /^(?:claude-)?(opus|sonnet|haiku|fable)(?:-(\d+)(?:[.-](\d{1,2})(?=-|$))?)?(?:-|$)/iu.exec(label);
  if (claude) {
    const [, family = "", major, minor] = claude;
    return family.charAt(0).toUpperCase() + family.slice(1) +
      (major ? ` ${major}${minor ? `.${minor}` : ""}` : "");
  }
  return label.replace(/^gpt(?=-)/iu, "GPT").replace(/^gemini(?=-)/iu, "Gemini")
    .replace(/-codex\b/iu, " Codex").replace(/^(GPT|Gemini)-/u, "$1 ")
    .replace(/-\d{8}$/u, "");
}

function rollUpRequests(threads: ReadonlyMap<string, ThreadShell>): Map<string, NonNullable<ThreadShell["request"]>> {
  const requests = new Map<string, NonNullable<ThreadShell["request"]>>();
  for (const child of threads.values()) {
    const request = child.request;
    if (!child.parentId || !child.activityRunStatus || child.creationSource === "provider" ||
      !request || request.kind === "auth_refresh" || (request.kind === "user_input" && !request.userOnly)) continue;
    const visited = new Set([child.id]);
    let parent = child.parentId;
    while (parent && !visited.has(parent)) {
      visited.add(parent);
      const existing = requests.get(parent);
      if (!existing || (existing.kind === "user_input" && request.kind !== "user_input")) {
        requests.set(parent, request);
      }
      parent = threads.get(parent)?.parentId ?? "";
    }
  }
  return requests;
}

export function normaliseThreads(input: {
  environmentId: string;
  env: string;
  projects: ReadonlyMap<string, string>;
  threads: ReadonlyMap<string, ThreadShell>;
  providers: ReadonlyMap<string, ProviderUsage>;
  now: number;
}): TaskObservation[] {
  const requests = rollUpRequests(input.threads);
  return [...input.threads.values()].map((thread) => {
    const childRequest = requests.get(thread.id);
    const pending = thread.request ?? childRequest;
    const phase = resolvePhase(thread, childRequest);
    const ended = phase === "completed" || phase === "failed" || phase === "interrupted"
      ? thread.latestRunCompletedAt
      : undefined;
    const parent = thread.delegatedFrom ? opaqueId("t", thread.delegatedFrom.environmentId, thread.delegatedFrom.threadId)
      : thread.parentId ? opaqueId("t", input.environmentId, thread.parentId)
      : undefined;
    const backgroundChildren = thread.background
      .filter((item) => item.kind === "subagent" && (item.childThreadId || item.taskId))
      .map((item) => item.childThreadId ? opaqueId("t", input.environmentId, item.childThreadId)
        : opaqueId("b", input.environmentId, thread.id, item.taskId));
    const kind = pending ? requestKind(pending) : undefined;
    const task: Task = {
      id: opaqueId("t", input.environmentId, thread.id),
      env: input.env,
      project: input.projects.get(thread.projectId) ?? "Project",
      title: thread.title,
      parent,
      phase,
      provider: input.providers.get(thread.providerInstanceId)?.driver ?? (thread.providerInstanceId ? providerId(thread.providerInstanceId) : "unknown"),
      model: modelLabel(thread.model),
      started: thread.activityRunStartedAt ?? thread.latestRunStartedAt ?? thread.latestRunRequestedAt,
      ended,
      limit_reset: phase === "limited" ? thread.usageLimitResetAt : undefined,
      request: pending && kind ? {
        id: opaqueId("r", input.environmentId, pending.id),
        kind,
        summary: kind === "approval" ? "Approval needed" : kind === "auth" ? "Sign-in needed" : "Input needed",
        blocking: pending.blocking,
      } : undefined,
    };
    const snoozedUntil = thread.snoozedUntil ?? 0;
    return {
      task,
      updated: thread.updatedAt,
      runId: thread.activityRunStatus ? thread.activeRunId ?? thread.latestRunId : thread.latestRunId,
      requestId: pending?.id,
      child: thread.child,
      backgroundChildren,
      snoozed: snoozedUntil > input.now || (ended !== undefined && snoozedUntil > ended &&
        (thread.snoozedAt ?? 0) <= ended),
      quiet: thread.stopRequested,
    };
  });
}
