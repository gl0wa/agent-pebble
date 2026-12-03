import type { TaskObservation } from "../adapter.js";
import { truncate } from "../../core/limits.js";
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
  subagent?: boolean;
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
  const subagent = lineage.relationshipToParent === "subagent" || Boolean(delegatedThread);
  const child = subagent || lineage.sideChat === true || lineage.workflowStep === true;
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
    subagent,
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

const DETAIL_LIMIT = 6;
const SUBAGENT_GRACE_SECONDS = 60;

export function activeThreadIds(
  threads: ReadonlyMap<string, ThreadShell>, watched: ReadonlySet<string>, voiceFocus?: ReadonlySet<string>,
): string[] {
  const requests = rollUpRequests(threads);
  return [...threads.values()].flatMap((thread) => {
    const phase = resolvePhase(thread, requests.get(thread.id));
    const waiting = phase === "waiting_approval" || phase === "waiting_input";
    const focused = voiceFocus?.has(thread.id) ?? false; // PoC companion: settled threads too while talked about
    return focused || waiting || phase === "starting" || phase === "running" ? [{ thread, waiting }] : [];
  }).sort((a, b) =>
    Number(voiceFocus?.has(b.thread.id) ?? false) - Number(voiceFocus?.has(a.thread.id) ?? false) ||
    Number(b.waiting) - Number(a.waiting) || Number(a.thread.child) - Number(b.thread.child) ||
    Number(watched.has(b.thread.id)) - Number(watched.has(a.thread.id)) ||
    b.thread.updatedAt - a.thread.updatedAt || a.thread.id.localeCompare(b.thread.id),
  ).slice(0, DETAIL_LIMIT).map(({ thread }) => thread.id);
}

export interface Subagent {
  id: string;
  parentNodeId?: string;
  childThreadId?: string;
  nativeId?: string;
  title?: string;
  provider: string;
  model: string;
  phase: Phase;
  progress?: Task["progress"];
  started?: number;
  ended?: number;
  updated: number;
  expiresAt?: number;
}

const subagentPhases = new Map<string, Phase>([
  ["idle", "idle"], ["pending", "queued"], ["running", "running"], ["waiting", "running"],
  ["completed", "completed"], ["failed", "failed"], ["cancelled", "interrupted"], ["interrupted", "interrupted"],
]);

/** Keep display metadata only, including when a snapshot contains full transcript records. */
export function readSubagent(value: unknown, now: number): Subagent | undefined {
  const raw = record(value);
  const id = optionalString(raw.id);
  const phase = subagentPhases.get(string(raw.status));
  if (!id || !phase || (raw.origin !== "provider_native" && raw.origin !== "app_owned")) return;
  const updated = epochSeconds(raw.updatedAt) ?? now;
  const ended = phase === "completed" || phase === "failed" || phase === "interrupted"
    ? epochSeconds(raw.completedAt) ?? updated
    : undefined;
  const label = optionalString(string(raw.progress).trim());
  const workflow = array(record(raw.workflow).agents);
  const done = workflow.filter((agent) => {
    const state = record(agent).state;
    return state === "completed" || state === "failed";
  }).length;
  const title = [raw.title, raw.description, raw.label].map((item) => string(item).trim()).find(Boolean);
  return {
    id, phase, updated, ended,
    parentNodeId: optionalString(raw.parentNodeId),
    childThreadId: optionalString(raw.childThreadId),
    nativeId: optionalString(record(raw.nativeTaskRef).nativeId),
    title: title && truncate(title, 64),
    provider: providerId(string(raw.driver)),
    model: modelLabel(string(raw.executedModel) || string(record(raw.modelSelection).model) || string(raw.model)),
    progress: workflow.length || label
      ? { done: workflow.length ? done : undefined, total: workflow.length || undefined, label: label && truncate(label, 32) }
      : undefined,
    started: epochSeconds(raw.startedAt),
    expiresAt: ended === undefined ? undefined : ended + SUBAGENT_GRACE_SECONDS,
  };
}

export function normaliseThreads(input: {
  environmentId: string;
  env: string;
  namespace?: string;
  delegatedNamespace?: (environmentId: string) => string | undefined;
  projects: ReadonlyMap<string, string>;
  threads: ReadonlyMap<string, ThreadShell>;
  providers: ReadonlyMap<string, ProviderUsage>;
  now: number;
  subagents?: ReadonlyMap<string, ReadonlyMap<string, Subagent>>;
}): TaskObservation[] {
  const namespace = input.namespace ?? input.environmentId;
  const requests = rollUpRequests(input.threads);
  const tasks = new Map<string, TaskObservation>();
  const idleSubagentIds = new Set<string>();
  for (const thread of input.threads.values()) {
    const childRequest = requests.get(thread.id);
    const pending = thread.request ?? childRequest;
    const phase = resolvePhase(thread, childRequest);
    const ended = phase === "completed" || phase === "failed" || phase === "interrupted"
      ? thread.latestRunCompletedAt
      : undefined;
    const delegatedNamespace = thread.delegatedFrom && (input.namespace === undefined
      ? thread.delegatedFrom.environmentId : input.delegatedNamespace?.(thread.delegatedFrom.environmentId));
    const parent = thread.delegatedFrom && delegatedNamespace ? opaqueId("t", delegatedNamespace, thread.delegatedFrom.threadId)
      : thread.parentId ? opaqueId("t", namespace, thread.parentId)
      : undefined;
    const representedChildren = new Set<string>();
    for (const subagent of input.subagents?.get(thread.id)?.values() ?? []) {
      representedChildren.add(subagent.id);
      if (subagent.nativeId) representedChildren.add(subagent.nativeId);
      if (subagent.childThreadId) representedChildren.add(subagent.childThreadId);
    }
    const backgroundChildren = thread.background
      .filter(({ kind, childThreadId, taskId }) => kind === "subagent" && (childThreadId || taskId) &&
        !representedChildren.has(taskId) && !representedChildren.has(childThreadId ?? ""))
      .map((item) => item.childThreadId ? opaqueId("t", namespace, item.childThreadId)
        : opaqueId("b", namespace, thread.id, item.taskId));
    const kind = pending ? requestKind(pending) : undefined;
    const task: Task = {
      id: opaqueId("t", namespace, thread.id),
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
        id: opaqueId("r", namespace, pending.id),
        kind,
        summary: kind === "approval" ? "Approval needed" : kind === "auth" ? "Sign-in needed" : "Input needed",
        blocking: pending.blocking,
      } : undefined,
    };
    if (phase === "idle" && thread.subagent) idleSubagentIds.add(task.id);
    const snoozedUntil = thread.snoozedUntil ?? 0;
    const settledChild = thread.subagent && (phase === "completed" || phase === "failed" || phase === "interrupted");
    tasks.set(task.id, {
      task,
      updated: thread.updatedAt,
      expiresAt: settledChild ? (ended ?? thread.updatedAt) + SUBAGENT_GRACE_SECONDS : undefined,
      runId: thread.activityRunStatus ? thread.activeRunId ?? thread.latestRunId : thread.latestRunId,
      requestId: pending?.id,
      child: thread.child,
      backgroundChildren,
      snoozed: snoozedUntil > input.now || (ended !== undefined && snoozedUntil > ended &&
        (thread.snoozedAt ?? 0) <= ended),
      quiet: thread.stopRequested,
    });
  }

  for (const [threadId, records] of input.subagents ?? []) {
    const parent = tasks.get(opaqueId("t", namespace, threadId));
    if (!parent) continue;
    const idsByNode = new Map<string, string>();
    const byTask = new Map<string, Subagent>();
    for (const subagent of records.values()) {
      if (subagent.phase === "idle" || (subagent.expiresAt !== undefined && subagent.expiresAt <= input.now)) continue;
      const id = subagent.childThreadId ? opaqueId("t", namespace, subagent.childThreadId)
        : opaqueId("b", namespace, threadId, subagent.id);
      if (id === parent.task.id) continue;
      idsByNode.set(subagent.id, id);
      const previous = byTask.get(id);
      // A delegated thread can carry more than one request from its parent over time.
      if (!previous || (subagent.expiresAt === undefined && previous.expiresAt !== undefined) ||
        ((subagent.expiresAt === undefined) === (previous.expiresAt === undefined) && subagent.updated >= previous.updated)) {
        byTask.set(id, subagent);
      }
    }
    for (const [id, subagent] of byTask) {
      const shell = tasks.get(id);
      const owner = idsByNode.get(subagent.parentNodeId ?? "");
      const shellPhase = shell?.task.phase;
      const phase = subagent.expiresAt === undefined &&
        (shellPhase === "waiting_approval" || shellPhase === "waiting_input" || shellPhase === "limited")
        ? shellPhase : subagent.phase;
      tasks.set(id, {
        ...shell,
        task: {
          ...shell?.task,
          id, phase,
          env: parent.task.env,
          project: shell?.task.project ?? parent.task.project,
          parent: owner && owner !== id ? owner : parent.task.id,
          title: subagent.title ?? shell?.task.title ?? "Subagent",
          provider: subagent.provider || shell?.task.provider || "unknown",
          model: subagent.model || shell?.task.model || "",
          started: subagent.started ?? shell?.task.started,
          ended: subagent.ended,
          progress: subagent.progress,
          request: phase === shellPhase ? shell?.task.request : undefined,
          limit_reset: phase === "limited" ? shell?.task.limit_reset : undefined,
        },
        updated: Math.max(subagent.updated, shell?.updated ?? 0),
        expiresAt: subagent.expiresAt,
        child: true,
      });
    }
  }
  return [...tasks.values()].filter(({ task }) => task.phase !== "idle" || !idleSubagentIds.has(task.id));
}
