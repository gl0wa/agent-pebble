import type { AdapterEvent, TaskObservation } from "../adapters/adapter.js";
import { boundedEnv, boundedNotice, boundedQuota, boundedTask } from "./limits.js";
import { NotificationGate } from "./notifications.js";
import { jsonBytes, nowSeconds, STATE_BYTES } from "./protocol.js";
import type { BridgeFrame, Env, Phase, Quota, StateFrame, Task } from "./protocol.js";

const PRIORITY: Record<Phase, number> = {
  waiting_approval: 0, waiting_input: 0, limited: 0, running: 1, starting: 1, queued: 1,
  idle: 2, failed: 0, interrupted: 3, completed: 3,
};
const RECENT_SECONDS = 24 * 60 * 60;
const QUOTA_STATUS_RANK = { unavailable: 0, stale: 1, ok: 2 };

function preferQuota(candidate: Quota, previous: Quota): boolean {
  const status = QUOTA_STATUS_RANK[candidate.status] - QUOTA_STATUS_RANK[previous.status];
  const recency = candidate.checked - previous.checked;
  if (candidate.provider === "codex") {
    const hasWindows = (quota: Quota) => quota.status !== "unavailable" && quota.windows.length > 0;
    const data = Number(hasWindows(candidate)) - Number(hasWindows(previous));
    return (data || recency || status) > 0;
  }
  return (status || recency) > 0;
}

function isSettled(phase: Phase): boolean {
  return phase === "completed" || phase === "failed" || phase === "interrupted";
}

function equal(a: unknown, b: unknown): boolean {
  return JSON.stringify(a) === JSON.stringify(b);
}

interface SourceState {
  envs: Map<string, Env>;
  tasks: Map<string, TaskObservation>;
  quotas: Map<string, Quota>;
}

export class StateStore {
  private readonly sources = new Map<string, SourceState>();
  private readonly gate = new NotificationGate();
  private state: StateFrame = { t: "state", seq: 0, tasks: [], quotas: [], envs: [] };

  constructor(private readonly now = nowSeconds) {}

  get current(): StateFrame {
    return this.state;
  }

  task(id: string): Task | undefined {
    const now = this.now();
    for (const source of this.sources.values()) {
      const observation = source.tasks.get(id);
      if (observation && (observation.expiresAt === undefined || observation.expiresAt > now)) return observation.task;
    }
  }

  observedTasks(now = this.now()): Task[] {
    const tasks = new Map<string, Task>();
    for (const { tasks: sourceTasks } of this.sources.values()) {
      for (const [id, { task, expiresAt }] of sourceTasks) {
        if (expiresAt === undefined || expiresAt > now) tasks.set(id, task);
      }
    }
    return [...tasks.values()];
  }

  briefTasks(now: number): Task[] {
    const online = new Set(this.current.envs.filter(env => env.online).map(env => env.id));
    const latest = new Map<string, TaskObservation>();
    for (const source of this.sources.values()) {
      for (const [id, entry] of source.tasks) latest.set(id, entry);
    }
    return this.current.tasks.filter(task => {
      const entry = latest.get(task.id);
      return entry && online.has(task.env) && !entry.snoozed && !entry.quiet &&
        !entry.child && !task.parent && (entry.expiresAt === undefined || entry.expiresAt > now);
    });
  }

  remove(source: string): BridgeFrame[] {
    this.sources.delete(source);
    return this.refresh();
  }

  apply(source: string, event: AdapterEvent): BridgeFrame[] {
    if (event.kind === "notify") return [boundedNotice(event.notice)];
    const now = this.now();
    const existing = this.sources.get(source) ?? { envs: new Map(), tasks: new Map(), quotas: new Map() };
    const replace = event.kind === "snapshot";
    const notices = [];
    if (event.envs) {
      if (replace) existing.envs.clear();
      for (const value of event.envs) {
        const env = boundedEnv(value);
        if (env.id) existing.envs.set(env.id, env);
      }
    }
    if (event.tasks) {
      if (replace) existing.tasks.clear();
      for (const observation of event.tasks) {
        const task = boundedTask(observation.task);
        if (!task.id) continue;
        existing.tasks.set(task.id, { ...observation, task });
        const notice = this.gate.observe(source, { ...observation, task }, replace && event.baseline === true, now);
        if (notice) notices.push(notice);
      }
    }
    if (event.kind === "patch") {
      for (const id of event.remove ?? []) existing.tasks.delete(id);
    }
    if (event.quotas) {
      if (replace) existing.quotas.clear();
      for (const value of event.quotas) {
        const quota = boundedQuota(value);
        if (quota.provider) existing.quotas.set(quota.provider, quota);
      }
    }
    this.sources.set(source, existing);
    return [...this.refresh(now, replace && event.resync === true), ...notices];
  }

  refresh(now = this.now(), resync = false): BridgeFrame[] {
    const next = this.project(now);
    const previous = this.state;
    if (resync) {
      this.state = { ...next, seq: previous.seq + 1 };
      return [this.state];
    }
    if (equal(previous, next)) return [];

    const oldTasks = new Map(previous.tasks.map((task) => [task.id, task]));
    const nextTasks = new Map(next.tasks.map((task) => [task.id, task]));
    const kept = previous.tasks.filter((task) => nextTasks.has(task.id));
    const inserted = next.tasks.filter((task) => !oldTasks.has(task.id));
    const oldProviders = previous.quotas.map((quota) => quota.provider);
    const newProviders = next.quotas.map((quota) => quota.provider);
    const appendedProviders = newProviders.filter((provider) => !oldProviders.includes(provider));
    if (
      !equal(previous.envs, next.envs) ||
      !equal([...kept, ...inserted].map((task) => task.id), next.tasks.map((task) => task.id)) ||
      !equal([...oldProviders, ...appendedProviders], newProviders)
    ) {
      this.state = { ...next, seq: previous.seq + 1 };
      return [this.state];
    }

    let seq = previous.seq;
    const frames: BridgeFrame[] = [];
    for (const task of previous.tasks) {
      if (!nextTasks.has(task.id)) frames.push({ t: "task.del", seq: ++seq, id: task.id });
    }
    for (const task of next.tasks) {
      if (!equal(oldTasks.get(task.id), task)) frames.push({ t: "task", seq: ++seq, task });
    }
    for (const [index, quota] of next.quotas.entries()) {
      if (!equal(previous.quotas[index], quota)) frames.push({ t: "quota", quota });
    }
    this.state = { ...next, seq };
    return frames;
  }

  private project(now: number): StateFrame {
    const envs = new Map<string, Env>();
    const tasks = new Map<string, TaskObservation>();
    const quotas = new Map<string, Quota>();
    for (const source of this.sources.values()) {
      for (const value of source.envs.values()) envs.set(value.id, value);
      for (const [id, value] of source.tasks) tasks.set(id, value);
      const online = [...source.envs.values()].some((env) => env.online);
      for (const quota of source.quotas.values()) {
        const candidate = !online && source.envs.size > 0 && quota.status === "ok"
          ? { ...quota, status: "stale" as const }
          : quota;
        const old = quotas.get(candidate.provider);
        if (!old || preferQuota(candidate, old)) {
          quotas.set(candidate.provider, candidate);
        }
      }
    }

    const next: StateFrame = {
      t: "state", seq: this.state.seq, tasks: [],
      envs: [...envs.values()].slice(0, 8),
      quotas: [...quotas.values()].sort((a, b) => a.provider.localeCompare(b.provider)).slice(0, 8),
    };
    const shownEnvs = new Set(next.envs.map((env) => env.id));
    const eligible = [...tasks.values()].filter(({ task, expiresAt }) =>
      (expiresAt === undefined || expiresAt > now) && (shownEnvs.has(task.env) || !envs.size),
    );
    const activeChildren = new Map<string, Set<string>>();
    for (const { task } of eligible) {
      if (task.parent && task.phase !== "idle" && !isSettled(task.phase)) {
        const children = activeChildren.get(task.parent) ?? new Set<string>();
        children.add(task.id);
        activeChildren.set(task.parent, children);
      }
    }

    const depths = new Map<string, number>();
    for (const { task } of eligible) {
      if (PRIORITY[task.phase] !== 1) continue;
      const ancestors = new Set([task.id]);
      let parent = task.parent;
      while (parent && !ancestors.has(parent)) {
        const ancestor = tasks.get(parent)?.task;
        if (!ancestor || PRIORITY[ancestor.phase] !== 1) break;
        ancestors.add(parent);
        parent = ancestor.parent;
      }
      depths.set(task.id, ancestors.size - 1);
    }
    const recency = ({ task, updated }: TaskObservation) => task.ended ?? updated;
    const byRecency = (a: TaskObservation, b: TaskObservation) =>
      recency(b) - recency(a) || a.task.id.localeCompare(b.task.id);
    const byPriority = (a: TaskObservation, b: TaskObservation) =>
      PRIORITY[a.task.phase] - PRIORITY[b.task.phase] ||
      (depths.get(a.task.id) ?? 0) - (depths.get(b.task.id) ?? 0) || byRecency(a, b);
    const active = eligible.filter(({ task }) => !isSettled(task.phase));
    const settled = eligible.filter((item) => isSettled(item.task.phase) && recency(item) >= now - RECENT_SECONDS)
      .sort(byRecency).slice(0, 8);
    for (const observation of [...active, ...settled].sort(byPriority)) {
      if (next.tasks.length === 24) break;
      const { task } = observation;
      const activeIds = activeChildren.get(task.id);
      const children = Math.max(task.children ?? 0, new Set([
        ...(activeIds ?? []), ...(observation.backgroundChildren ?? []),
      ]).size);
      const withChildren = children > 0 ? { ...task, children } : task;
      next.tasks.push(withChildren);
      // Reserve the largest possible serialised sequence number for a later delta.
      if (jsonBytes({ ...next, seq: Number.MAX_SAFE_INTEGER }) > STATE_BYTES) {
        next.tasks.pop();
        break;
      }
    }
    return next;
  }
}
