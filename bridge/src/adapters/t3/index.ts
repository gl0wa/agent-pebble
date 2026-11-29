import { setTimeout as delay } from "node:timers/promises";
import type { AdapterEvent, OrchestratorAdapter } from "../adapter.js";
import { array, integer, nowSeconds, record, string } from "../../core/protocol.js";
import { CliError } from "../../config.js";
import type { Quota } from "../../core/protocol.js";
import { activeThreadIds, normaliseThreads, readProvider, readSubagent, readThread } from "./normalise.js";
import type { ProviderUsage, Subagent, ThreadShell } from "./normalise.js";
import { describeT3, resolveT3Url, subscribeT3, T3ConnectionError, ticketUrl } from "./rpc.js";

export interface T3Options {
  id: string;
  name: string;
  url?: string;
  token: () => Promise<string>;
  warn?: (message: string) => void;
}

export class T3Adapter implements OrchestratorAdapter {
  readonly id: string;
  private cursor?: number;
  private environmentId?: string;
  private readonly projects = new Map<string, string>();
  private readonly threads = new Map<string, ThreadShell>();
  private readonly subagents = new Map<string, Map<string, Subagent>>();
  private watched = new Set<string>();
  private readonly providers = new Map<string, ProviderUsage>();

  constructor(private readonly options: T3Options) {
    this.id = options.id;
  }

  async run(emit: (event: AdapterEvent) => void, signal: AbortSignal): Promise<void> {
    const env = (online: boolean) => emit({
      kind: "snapshot",
      envs: [{ id: this.id, name: this.options.name, kind: "t3", online }],
    });
    let backoff = 1000;
    let lastFailure: string | undefined;
    env(false);
    while (!signal.aborted) {
      try {
        const base = await resolveT3Url(this.options.url);
        const identity = await describeT3(base, signal);
        if (this.environmentId && identity !== this.environmentId) {
          this.cursor = undefined;
          this.projects.clear();
          this.threads.clear();
          this.subagents.clear();
          this.providers.clear();
          emit({ kind: "snapshot", tasks: [], quotas: [] });
        }
        this.environmentId = identity;

        const url = await ticketUrl(base, await this.options.token(), signal);
        await subscribeT3({
          url, signal, cursor: this.cursor,
          threadIds: () => this.watched,
          threadChunk: (threadId, values) => {
            if (this.updateSubagents(threadId, values)) this.publish(emit, identity, false, false);
          },
          chunk: (channel, values) => {
            if (channel === "config") {
              if (this.updateProviders(values)) this.publish(emit, identity, true, this.cursor === undefined);
              return;
            }
            let baseline = false;
            let changed = false;
            let synchronized = false;
            for (const value of values) {
              const item = record(value);
              if (item.kind === "synchronized") synchronized = true;
              else if (item.kind === "snapshot") {
                const snapshot = record(item.snapshot);
                // Enrichment snapshots contain only a subset of project rows. Their sequence
                // can be ahead of replayed thread deltas, so they never advance the cursor.
                const enrich = Array.isArray(item.resolvedRepositoryIdentityRoots);
                if (!enrich) {
                  const cursor = integer(snapshot.snapshotSequence);
                  if (cursor === undefined || !Array.isArray(snapshot.threads)) throw new Error();
                  this.cursor = cursor;
                  baseline = true;
                  this.projects.clear();
                  this.threads.clear();
                  for (const value of snapshot.threads) {
                    const thread = readThread(value);
                    if (thread) this.threads.set(thread.id, thread);
                  }
                }
                for (const value of array(snapshot.projects)) this.putProject(record(value));
                changed = true;
              } else if (item.kind === "snapshot-required") {
                this.cursor = undefined;
                throw new Error();
              } else {
                changed = this.applyDelta(item) || changed;
              }
            }
            if (changed || synchronized) {
              this.watched = new Set(activeThreadIds(this.threads, this.watched));
              const pruned = this.pruneSubagents(nowSeconds());
              if (changed || pruned) this.publish(emit, identity, false, baseline);
            }
            if (synchronized) {
              env(true);
              backoff = 1000;
              lastFailure = undefined;
            }
          },
        });
      } catch (error) {
        if (signal.aborted) break;
        this.watched.clear();
        if (this.pruneSubagents(nowSeconds()) && this.environmentId) {
          this.publish(emit, this.environmentId, false, false);
        }
        env(false);
        const message = error instanceof T3ConnectionError || error instanceof CliError
          ? error.message : "T3 runtime or credential file could not be read";
        if (message !== lastFailure) this.options.warn?.(`[${this.id}] ${message}. Retrying.`);
        lastFailure = message;
        await delay(backoff + Math.floor(Math.random() * 250), undefined, { signal }).catch(() => {});
        backoff = Math.min(backoff * 2, 30_000);
      }
    }
  }

  private putProject(project: Record<string, unknown>) {
    const id = string(project.id);
    if (id) this.projects.set(id, string(project.title, "Project"));
  }

  private applyDelta(item: Record<string, unknown>): boolean {
    const sequence = integer(item.sequence);
    if (sequence === undefined || this.cursor === undefined || sequence < this.cursor) return false;
    switch (item.kind) {
      case "project.updated":
        this.putProject(record(item.project));
        break;
      case "project.removed":
        this.projects.delete(string(item.projectId));
        break;
      case "thread.updated": {
        const thread = readThread(item.thread);
        if (thread && item.location === "active") this.threads.set(thread.id, thread);
        else this.threads.delete(string(record(item.thread).id));
        break;
      }
      case "thread.removed":
        // Moving a thread may emit a removal for the archive and an active upsert.
        if (item.location === "active") this.threads.delete(string(item.threadId));
        break;
      default:
        return false;
    }
    this.cursor = sequence;
    return true;
  }

  private updateProviders(values: unknown[]): boolean {
    let changed = false;
    for (const value of values) {
      const item = record(value);
      const raw = item.type === "snapshot" ? record(item.config).providers
        : item.type === "providerStatuses" ? record(item.payload).providers
        : undefined;
      if (!Array.isArray(raw)) continue;
      this.providers.clear();
      for (const value of raw) {
        const provider = readProvider(value);
        if (provider) this.providers.set(provider.instance, provider);
      }
      changed = true;
    }
    return changed;
  }

  private updateSubagents(threadId: string, values: unknown[] | null): boolean {
    const now = nowSeconds();
    const subagents = this.subagents.get(threadId) ?? new Map<string, Subagent>();
    let changed = false;
    const clearActive = () => {
      for (const [id, subagent] of subagents) {
        if (subagent.expiresAt !== undefined) continue;
        subagents.delete(id);
        changed = true;
      }
    };
    const upsert = (value: unknown) => {
      const subagent = readSubagent(value, now);
      if (!subagent) return;
      if (subagent.phase === "idle" || (subagent.expiresAt !== undefined && subagent.expiresAt <= now)) {
        changed = subagents.delete(subagent.id) || changed;
      } else {
        subagents.set(subagent.id, subagent);
        changed = true;
      }
    };
    if (!values) clearActive();
    for (const value of values ?? []) {
      const item = record(value);
      if (item.kind === "snapshot") {
        clearActive();
        for (const raw of array(record(item.projection).subagents)) upsert(raw);
      } else if (item.kind === "event") {
        const event = record(item.event);
        if (event.type === "subagent.updated") upsert(event.payload);
      }
    }
    if (subagents.size) this.subagents.set(threadId, subagents);
    const pruned = this.pruneSubagents(now);
    return changed || pruned;
  }

  private pruneSubagents(now: number): boolean {
    let changed = false;
    for (const [threadId, subagents] of this.subagents) {
      for (const [id, subagent] of subagents) {
        const keep = this.threads.has(threadId) &&
          (subagent.expiresAt === undefined ? this.watched.has(threadId) : subagent.expiresAt > now);
        if (keep) continue;
        subagents.delete(id);
        changed = true;
      }
      if (!subagents.size) this.subagents.delete(threadId);
    }
    return changed;
  }

  private publish(emit: (event: AdapterEvent) => void, identity: string, includeQuotas: boolean, baseline: boolean) {
    const quotaByDriver = new Map<string, Quota>();
    const statusRank = { unavailable: 0, stale: 1, ok: 2 };
    if (includeQuotas) {
      for (const { quota } of this.providers.values()) {
        if (!quota) continue;
        const old = quotaByDriver.get(quota.provider);
        if (!old || statusRank[quota.status] > statusRank[old.status] ||
          (quota.status === old.status && quota.checked > old.checked)) {
          quotaByDriver.set(quota.provider, quota);
        }
      }
    }
    emit({
      kind: "snapshot", baseline, resync: baseline && !includeQuotas,
      tasks: normaliseThreads({
        environmentId: identity, env: this.id, projects: this.projects,
        threads: this.threads, providers: this.providers, subagents: this.subagents, now: nowSeconds(),
      }),
      quotas: includeQuotas ? [...quotaByDriver.values()] : undefined,
    });
  }
}
