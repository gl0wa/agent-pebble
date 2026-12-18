import { opaqueId } from "../../core/notifications.js";
import type { Task } from "../../core/protocol.js";
import type { AdapterEvent, TaskObservation } from "../adapter.js";
import { SOURCES } from "./events.js";
import type { HookEvent, StandaloneProvider } from "./events.js";

export interface SessionOptions {
  idleSeconds: number;
  expireSeconds: number;
  dedupT3: boolean;
}

interface Session {
  task: Task;
  seenAt: number;
  eventAt: number;
  t3: boolean;
  turn?: string;
  runId?: string;
  closed?: boolean;
}

const MAX_SESSIONS = 256;

export class StandaloneSessions {
  private readonly sessions = new Map<string, Session>();
  private readonly source;

  constructor(provider: StandaloneProvider, private readonly emit: (event: AdapterEvent) => void) {
    this.source = SOURCES[provider];
    this.emit({ kind: "snapshot", envs: [{ ...this.source, kind: this.source.id, online: true }] });
  }

  observe(event: HookEvent, now: number, options: SessionOptions): void {
    if (event.t3 && options.dedupT3) return;
    const rootId = opaqueId("t", this.source.id, event.session);
    const id = event.child ? opaqueId("t", rootId, event.child) : rootId;
    const existing = this.sessions.get(id);
    const root = this.sessions.get(rootId);

    if (root?.closed && (event.kind !== "start" || event.at <= root.eventAt)) return;
    if (existing && event.at <= existing.eventAt) {
      // A background SessionStart can arrive after the first prompt or tool.
      if (event.kind === "start" && event.model && !existing.task.model) {
        existing.task.model = event.model;
        this.emit({ kind: "patch", tasks: [this.observation(existing, options)] });
      }
      return;
    }
    if (!existing && event.kind === "model") return;

    const entry = existing ?? this.create(event, id, now, event.child ? rootId : undefined);
    if (event.kind !== "start" && entry.turn && event.turn && entry.turn !== event.turn &&
        ["approval", "complete", "fail", "interrupt", "idle"].includes(event.kind) && entry.task.ended === undefined) return;
    entry.eventAt = event.at;
    entry.seenAt = now;
    entry.t3 = event.t3;
    if (event.model) entry.task.model = event.model;

    const tasks: TaskObservation[] = [];
    const remove: string[] = [];
    if (event.child) {
      const parent = root ?? this.create({ ...event, model: undefined }, rootId, now);
      parent.seenAt = now;
      this.keep(parent);
      tasks.push(this.observation(parent, options));
    }
    this.transition(entry, event, now);
    this.keep(entry);

    if (event.kind === "end") this.removeChildren(id, remove);
    while (this.sessions.size > MAX_SESSIONS) {
      const oldest = this.sessions.keys().next().value!;
      this.sessions.delete(oldest);
      remove.push(oldest);
      this.removeChildren(oldest, remove);
    }
    if (entry.closed && entry.task.phase === "idle") remove.push(id);
    else tasks.push(this.observation(entry, options));
    this.emit({ kind: "patch", tasks, remove });
  }

  sweep(now: number, options: SessionOptions, refresh = false): void {
    const tasks: TaskObservation[] = [];
    const remove: string[] = [];
    for (const [id, entry] of this.sessions) {
      const elapsed = now - entry.seenAt;
      if (elapsed >= options.expireSeconds || (options.dedupT3 && entry.t3)) {
        this.sessions.delete(id);
        remove.push(id);
        continue;
      }
      const { phase } = entry.task;
      if (!entry.closed && elapsed >= options.idleSeconds && phase !== "waiting_approval") entry.task.phase = "idle";
      if (phase !== entry.task.phase || (refresh && !(entry.closed && phase === "idle"))) {
        tasks.push(this.observation(entry, options));
      }
    }
    if (tasks.length || remove.length) this.emit({ kind: "patch", tasks, remove });
  }

  private create(event: HookEvent, id: string, now: number, parent?: string): Session {
    return {
      eventAt: 0, seenAt: now, t3: event.t3,
      task: { id, env: this.source.id, project: event.project, provider: event.provider,
        title: `${event.project} · ${parent ? "Agent" : "Session"} ${id.slice(-6)}`,
        phase: "idle", model: event.model ?? "", parent },
    };
  }

  private keep(entry: Session): void {
    this.sessions.delete(entry.task.id);
    this.sessions.set(entry.task.id, entry);
  }

  private removeChildren(parent: string, remove: string[]): void {
    for (const [id, entry] of this.sessions) {
      if (entry.task.parent !== parent) continue;
      this.sessions.delete(id);
      remove.push(id);
    }
  }

  private transition(entry: Session, event: HookEvent, now: number): void {
    const { task } = entry;
    const sameTurn = Boolean(event.turn && event.turn === entry.turn);
    switch (event.kind) {
      case "start":
        if (event.compact || (!entry.closed && (task.phase === "running" || task.request))) return;
        entry.closed = false;
        entry.turn = undefined;
        entry.runId = undefined;
        task.phase = "idle";
        delete task.started;
        delete task.ended;
        return;
      case "model":
        return;
      case "idle":
        task.phase = "idle";
        delete task.request;
        return;
      case "end":
        entry.closed = true;
        if (task.phase === "running" || task.phase === "waiting_approval") {
          task.phase = "interrupted";
          task.ended = now;
        }
        delete task.request;
        return;
      case "complete":
      case "child_stop":
      case "fail":
      case "interrupt":
        if (task.ended !== undefined && (!event.turn || sameTurn)) return;
        this.begin(entry, event, now);
        task.phase = event.kind === "fail" ? "failed" : event.kind === "interrupt" ? "interrupted" : "completed";
        task.ended = now;
        delete task.request;
        return;
      case "prompt":
        if (sameTurn && (task.ended !== undefined || task.request)) return;
        this.begin(entry, event, now, !event.turn);
        break;
      case "approval":
        if (task.ended !== undefined && sameTurn) return;
        this.begin(entry, event, now);
        task.request ??= { id: opaqueId("r", task.id, entry.runId!, String(event.at)),
          kind: "approval", summary: "Approval needed", blocking: true };
        task.phase = "waiting_approval";
        return;
      case "tool":
      case "tool_done":
      case "child_start":
        if (task.ended !== undefined && (sameTurn || (!event.turn && event.kind === "tool_done"))) return;
        this.begin(entry, event, now);
        if (event.kind === "tool_done") delete task.request;
        break;
    }
    task.phase = task.request ? "waiting_approval" : "running";
  }

  private begin(entry: Session, event: HookEvent, now: number, force = false): void {
    const { task } = entry;
    if (force || !entry.runId || task.ended !== undefined || (event.turn && entry.turn && event.turn !== entry.turn)) {
      entry.runId = opaqueId("r", task.id, event.turn ?? String(event.at));
      entry.turn = event.turn;
      task.started = now;
      delete task.ended;
      delete task.request;
    } else if (event.turn) entry.turn = event.turn;
  }

  private observation(entry: Session, { expireSeconds }: SessionOptions): TaskObservation {
    return { task: entry.task, updated: entry.seenAt, expiresAt: entry.seenAt + expireSeconds,
      runId: entry.runId, requestId: entry.task.request?.id };
  }
}
