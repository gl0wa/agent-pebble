import { randomUUID } from "node:crypto";
import { setTimeout as delay } from "node:timers/promises";
import { isDeepStrictEqual } from "node:util";
import type { AdapterEvent, OrchestratorAdapter } from "../adapter.js";
import { truncate } from "../../core/limits.js";
import { opaqueId } from "../../core/notifications.js";
import { array, integer, nowSeconds, record, string } from "../../core/protocol.js";
import { CliError } from "../../config.js";
import type { DeviceResponse, Quota, RespondError, VoiceProject } from "../../core/protocol.js";
import type { VoiceAction } from "../../voice/session.js";
import { activeThreadIds, epochSeconds, normaliseThreads, readProvider, readSubagent, readThread } from "./normalise.js";
import type { ProviderUsage, Subagent, ThreadShell } from "./normalise.js";
import { allowsCredentials, type T3Credential } from "./auth.js";
import { describeT3, operateRpc, resolveT3Url, sessionScopes, subscribeT3, T3ConnectionError, ticketUrl } from "./rpc.js";
import type { ModelSelection, OperateRequest, RespondCommand } from "./rpc.js";
import { ThreadActivity } from "./activity.js";
import { ThreadRequests } from "./requests.js";
import { modelSelection, providerVoiceDefault, voiceDefaults } from "./voice.js";

export interface T3Options {
  id: string;
  name: string;
  url?: string;
  token: (base: URL, signal: AbortSignal) => Promise<T3Credential>;
  operateToken?: (base: URL, signal: AbortSignal) => Promise<T3Credential | undefined>;
  respondEnabled?: () => boolean;
  codexFallback?: () => boolean;
  delegatedNamespace?: (environmentId: string) => string | undefined;
  onIdentity?: () => void;
  warn?: (message: string) => void;
}

interface OperateSession {
  base: URL;
  signal: AbortSignal;
  credential?: T3Credential;
  probe?: Promise<void>;
}

interface T3VoiceProject {
  id: string;
  target: string;
  name: string;
  updated: number;
  model?: ModelSelection;
}

export class T3Adapter implements OrchestratorAdapter {
  readonly id: string;
  private cursor?: number;
  private contextOnline = false;
  private environmentId?: string;
  private readonly projects = new Map<string, string>();
  private readonly voiceProjectRows = new Map<string, T3VoiceProject>();
  private voiceSettings = voiceDefaults(undefined);
  private voiceProvider?: ModelSelection;
  private codexDefault?: ModelSelection;
  private readonly voiceCatalog = new Map<string, Set<string>>();
  private readonly threads = new Map<string, ThreadShell>();
  private readonly subagents = new Map<string, Map<string, Subagent>>();
  private watched = new Set<string>();
  private readonly providers = new Map<string, ProviderUsage>();
  private readonly requests = new Map<string, ThreadRequests>();
  private readonly activity = new Map<string, ThreadActivity>();
  private readonly targets = new Map<string, ThreadShell>();
  private readonly responding = new Set<string>();
  private readonly answered = new Set<string>();
  private readonly voiceFocus = new Map<AbortSignal, string>();
  private readonly detailWaiters = new Set<() => void>();
  private refreshDetails?: () => void;
  private operate?: OperateSession;
  private emit?: (event: AdapterEvent) => void;

  constructor(private readonly options: T3Options) {
    this.id = options.id;
  }

  get identity(): string | undefined { return this.environmentId; }

  get namespace(): string { return JSON.stringify([this.id, this.environmentId]); }

  refresh(): void {
    if (this.emit && this.environmentId) this.publish(this.emit, this.environmentId, false, false);
  }

  refreshOperate(): void {
    const operate = this.operate;
    if (!operate || operate.probe) return;
    operate.probe = this.probeOperate(operate).finally(() => { operate.probe = undefined; });
  }

  invalidateOperate(): void {
    if (!this.operate?.credential) return;
    this.operate.credential = undefined;
    this.refresh();
  }

  voiceQuestion(task: string): string | undefined {
    return this.freeTextTarget(task)?.key;
  }

  async prepareVoiceTask(task: string, signal: AbortSignal): Promise<boolean> {
    const thread = this.targets.get(task);
    const request = thread?.request;
    if (!thread || request?.kind !== "user_input" || request.userOnly) return true;
    if (signal.aborted) return false;
    if (!this.voiceFocus.has(signal)) {
      this.voiceFocus.set(signal, task);
      this.updateWatched();
      this.refreshDetails?.();
      signal.addEventListener("abort", () => {
        this.voiceFocus.delete(signal);
        this.updateWatched();
        this.refreshDetails?.();
      }, { once: true });
    }
    const ready = () => this.requests.get(thread.id)?.hasQuestionContext(request.id) === true;
    if (ready()) return true;
    return new Promise<boolean>((resolve) => {
      const finish = (ready: boolean) => {
        clearTimeout(timer);
        this.detailWaiters.delete(check);
        signal.removeEventListener("abort", stop);
        resolve(ready);
      };
      const check = () => { if (ready()) finish(true); };
      const stop = () => finish(false);
      const timer = setTimeout(stop, 1500);
      this.detailWaiters.add(check);
      signal.addEventListener("abort", stop, { once: true });
    });
  }

  /** PoC companion: watch the task's thread while the signal lives and return a digest of its recent items. */
  async voiceContext(task: string, signal: AbortSignal, waitMs = 2500): Promise<string | undefined> {
    const thread = this.targets.get(task);
    if (!thread || signal.aborted || !this.contextOnline) return;
    if (!this.voiceFocus.has(signal)) {
      this.voiceFocus.set(signal, task);
      this.updateWatched();
      this.refreshDetails?.();
      signal.addEventListener("abort", () => {
        this.voiceFocus.delete(signal);
        this.updateWatched();
        this.refreshDetails?.();
      }, { once: true });
    }
    const ready = () => this.activity.get(thread.id)?.ready === true;
    if (!ready()) {
      await new Promise<void>((resolve) => {
        const finish = () => { clearTimeout(timer); this.detailWaiters.delete(check); signal.removeEventListener("abort", finish); resolve(); };
        const check = () => { if (ready()) finish(); };
        const timer = setTimeout(finish, waitMs);
        this.detailWaiters.add(check);
        signal.addEventListener("abort", finish, { once: true });
      });
    }
    const activity = this.activity.get(thread.id);
    if (activity && process.env.PEBBLE_COMPANION_SHAPES) this.options.warn?.(`companion shapes: ${[...activity.shapes].join(" | ")}`);
    return signal.aborted || !this.contextOnline ? undefined : activity?.digest() || undefined;
  }

  contextCatalog(): import("../../voice/lookup.js").ContextEntry[] {
    if (!this.contextOnline) return [];
    return [...this.targets.entries()].sort((a, b) => b[1].updatedAt - a[1].updatedAt).slice(0, 256)
      .map(([id, thread]) => ({ id, env: this.id, environmentName: this.options.name, projectId: thread.projectId,
        project: this.projects.get(thread.projectId) ?? "Project", title: thread.title }));
  }

  canVoiceAct(task: string): boolean {
    return Boolean(this.operate?.credential && this.targets.has(task));
  }

  voiceProjects(task?: string): VoiceProject[] {
    if (!this.operate?.credential) return [];
    const focused = task ? this.targets.get(task)?.projectId : undefined;
    const activity = new Map<string, number>();
    for (const thread of this.threads.values()) {
      activity.set(thread.projectId, Math.max(activity.get(thread.projectId) ?? 0, thread.updatedAt));
    }
    const recency = ({ id, updated }: T3VoiceProject) => Math.max(updated, activity.get(id) ?? 0);
    return [...this.voiceProjectRows.values()]
      .sort((a, b) => Number(b.id === focused) - Number(a.id === focused) ||
        recency(b) - recency(a) || a.name.localeCompare(b.name) || a.id.localeCompare(b.id))
      .slice(0, 6)
      .map(({ target, name }) => ({ id: target, name }));
  }

  hasVoiceProject(target: string): boolean {
    return Boolean(this.voiceProject(target));
  }

  private voiceProject(target: string): T3VoiceProject | undefined {
    return [...this.voiceProjectRows.values()].find((project) => project.target === target);
  }

  async dispatchVoice(action: VoiceAction, text: string, canSend: () => boolean, signal: AbortSignal): Promise<{ text: string } | { error: string }> {
    if (!this.operate?.credential) return { error: "disabled" };
    const pending = action.intent === "answer" ? this.freeTextTarget(action.task) : undefined;
    if (action.intent === "answer" && pending?.key !== action.question) return { error: "question expired" };
    const lock = pending?.requestKey;
    if (lock && this.responding.has(lock)) return { error: "already answering" };
    if (lock) this.responding.add(lock);
    let resultText = "";
    let answering = false;
    let unavailable: string | undefined;
    try {
      const error = await this.dispatchOperate(() => {
        if (!canSend()) return;
        if (action.intent === "new") {
          const project = this.voiceProject(action.project);
          if (!project) {
            unavailable = "project expired";
            return;
          }
          const launch = this.voiceLaunch(project, text);
          if (!launch) {
            unavailable = "no default model available";
            return;
          }
          const selected = launch.payload.modelSelection;
          const catalog = this.voiceCatalog.get(selected.instanceId);
          if (catalog && !catalog.has(selected.model)) {
            const allowCodex = selected.instanceId === "opencode" &&
              selected.model === "meta/muse-spark-1.3-contributor" && this.options.codexFallback?.();
            if (!allowCodex || !this.codexDefault) {
              unavailable = allowCodex ? "Muse and Codex unavailable. Check T3." : "Model unavailable. Change the T3 default.";
              return;
            }
            // Never carry OpenCode options into a different provider.
            launch.payload.modelSelection = this.codexDefault;
            resultText = `Muse unavailable. Started with Codex in ${project.name}.`;
          } else {
            resultText = `Started a thread in ${project.name}.`;
          }
          return launch;
        }
        const thread = this.targets.get(action.task);
        if (!thread) return;
        if (action.intent === "answer") {
          const current = this.freeTextTarget(action.task);
          if (!current || current.key !== action.question) {
            unavailable = "question expired";
            return;
          }
          answering = true;
          resultText = "Answer sent.";
          return { tag: "orchestration.dispatchCommand", payload: {
            type: "runtime-request.respond", commandId: randomUUID(), threadId: thread.id,
            requestId: current.requestId, answers: { [current.questionId]: text },
          } };
        }
        resultText = `Sent to ${truncate(thread.title, 64)}.`;
        return { tag: "orchestration.dispatchCommand", payload: {
          type: "message.dispatch", commandId: randomUUID(), threadId: thread.id, messageId: randomUUID(),
          text, attachments: [], createdBy: "user", creationSource: "mobile",
          dispatchMode: { type: "start_immediately" }, deliveryIntent: "auto",
        } };
      }, signal, action.intent === "new" ? 13_000 : undefined);
      if (error) return { error: unavailable ?? error };
      if (lock && action.intent === "answer" && this.freeTextTarget(action.task)?.requestKey === lock) {
        this.answered.add(lock);
        this.refresh();
      }
      return { text: resultText };
    } catch {
      // A lost upstream reply cannot tell us whether the answer was applied.
      if (answering && lock && action.intent === "answer" && this.freeTextTarget(action.task)?.requestKey === lock) {
        this.answered.add(lock);
        this.refresh();
      }
      if (!signal.aborted) this.refreshOperate();
      return { error: "dispatch failed" };
    } finally {
      if (lock) this.responding.delete(lock);
    }
  }

  private freeTextTarget(task: string) {
    const thread = this.targets.get(task);
    const request = thread?.request;
    if (!thread || request?.kind !== "user_input" || request.userOnly) return;
    const requestKey = opaqueId("r", this.namespace, request.id);
    if (this.answered.has(requestKey)) return;
    const question = this.requests.get(thread.id)?.freeText(request.id);
    if (!question) return;
    return { key: opaqueId("q", requestKey, question.id, question.context), requestKey, requestId: request.id, questionId: question.id };
  }

  private voiceLaunch(project: T3VoiceProject, text: string): Extract<OperateRequest, { tag: "orchestration.launchThread" }> | undefined {
    const { model, mode, overrides, folded } = this.voiceSettings;
    const override = overrides.get(project.id);
    const configured = override?.model !== undefined ? override.model
      : (!folded ? project.model : undefined) ?? model;
    let selection = configured ?? this.voiceProvider;
    if (!selection) {
      const recent = [...this.threads.values()].filter((thread) => thread.projectId === project.id &&
        thread.providerInstanceId && thread.model).sort((a, b) => b.updatedAt - a.updatedAt)[0];
      if (recent) selection = { instanceId: recent.providerInstanceId, model: recent.model };
    }
    if (!selection) return;
    return { tag: "orchestration.launchThread", payload: {
      commandId: randomUUID(), threadId: randomUUID(), projectId: project.id, creationSource: "mobile",
      title: "Voice task", generateTitle: false, modelSelection: selection,
      runtimeMode: override?.mode ?? mode ?? "approval-required", interactionMode: "default",
      workspaceStrategy: { type: "root" }, initialMessage: { messageId: randomUUID(), text, attachments: [] },
    } };
  }

  async dispatchOperate(
    prepare: () => OperateRequest | undefined, cancellation?: AbortSignal, timeout?: number,
  ): Promise<"disabled" | "expired" | undefined> {
    const operate = this.operate;
    const credential = operate?.credential;
    if (!operate || !credential) return "disabled";
    const { base } = operate;
    const signal = cancellation ? AbortSignal.any([operate.signal, cancellation]) : operate.signal;
    const authorized = async () => {
      const latest = await this.options.operateToken?.(base, signal);
      return this.operate === operate && operate.credential === credential && latest !== undefined &&
        isDeepStrictEqual(latest, credential);
    };
    if (!await authorized()) return "disabled";
    const url = await ticketUrl(base, credential, signal);
    const sent = await operateRpc(url, signal, async () => await authorized() ? prepare() : undefined, timeout);
    return sent ? undefined : "expired";
  }

  async respond(input: DeviceResponse, canSend: () => boolean): Promise<RespondError | undefined> {
    if (!this.operate?.credential) return "disabled";
    const target = this.targets.get(input.task);
    const pending = target?.request;
    if (!target || !pending || opaqueId("r", this.namespace, pending.id) !== input.request) return "expired";
    const { id: threadId } = target;
    const { id: requestId } = pending;
    const key = input.request;
    const choices = () => this.requests.get(threadId)?.choices(requestId, pending.kind) ?? [];
    if (this.responding.has(key) || this.answered.has(key)) return "already answered";
    if (!this.requests.get(threadId)?.isPending(requestId)) return "expired";
    const choice = choices().find(({ id }) => id === input.option);
    if (!choice) return "invalid option";
    this.responding.add(key);
    try {
      const { decision, answers } = choice;
      const command: RespondCommand = {
        type: "runtime-request.respond", commandId: randomUUID(), threadId, requestId, decision, answers,
      };
      const error = await this.dispatchOperate(() => canSend() &&
        this.targets.get(input.task)?.request?.id === requestId && choices().includes(choice)
        ? { tag: "orchestration.dispatchCommand", payload: command } : undefined);
      if (error) return error;
      if (this.targets.get(input.task)?.request?.id === requestId) this.answered.add(key);
      this.refresh();
    } catch {
      if (!choices().length || this.targets.get(input.task)?.request?.id !== requestId) return "expired";
      this.refreshOperate();
      return "dispatch failed";
    } finally {
      this.responding.delete(key);
    }
  }

  private async probeOperate(operate: OperateSession): Promise<void> {
    let authorized: T3Credential | undefined;
    try {
      const { base, signal } = operate;
      const credential = await this.options.operateToken?.(base, signal);
      if (credential && (await sessionScopes(base, credential, signal)).includes("orchestration:operate")) {
        const latest = await this.options.operateToken?.(base, signal);
        if (isDeepStrictEqual(credential, latest)) authorized = latest;
      }
    } catch {
      // Scope validation fails closed. Read-only activity remains available.
    }
    if (this.operate !== operate || operate.signal.aborted) return;
    if (isDeepStrictEqual(operate.credential, authorized)) return;
    operate.credential = authorized;
    this.refresh();
  }

  async run(emit: (event: AdapterEvent) => void, signal: AbortSignal): Promise<void> {
    this.emit = emit;
    const env = (online: boolean) => {
      this.contextOnline = online;
      if (!online) this.activity.clear();
      emit({ kind: "snapshot", envs: [{ id: this.id, name: this.options.name, kind: "t3", online }] });
    };
    let backoff = 1000;
    let lastFailure: string | undefined;
    env(false);
    while (!signal.aborted) {
      const connection = new AbortController();
      const connectionSignal = AbortSignal.any([signal, connection.signal]);
      let renewal: NodeJS.Timeout | undefined;
      try {
        const base = await resolveT3Url(this.options.url);
        const identity = await describeT3(base, signal);
        if (this.environmentId && identity !== this.environmentId) {
          this.cursor = undefined;
          this.projects.clear();
          this.voiceProjectRows.clear();
          this.threads.clear();
          this.subagents.clear();
          this.providers.clear();
          this.voiceCatalog.clear();
          this.voiceProvider = undefined;
          this.codexDefault = undefined;
          this.answered.clear();
          emit({ kind: "snapshot", tasks: [], quotas: [] });
        }
        if (this.environmentId !== identity) {
          this.environmentId = identity;
          this.options.onIdentity?.();
        }

        const readToken = await this.options.token(base, connectionSignal);
        const scopes = await sessionScopes(base, readToken, signal);
        if (scopes.length !== 1 || scopes[0] !== "orchestration:read") {
          throw new T3ConnectionError("Subscriptions require an orchestration:read-only T3 session");
        }
        const url = await ticketUrl(base, readToken, signal);
        if (typeof readToken !== "string" && readToken.privateKey) {
          // Renew even while the ticketed WebSocket is healthy so it can outlive the access token.
          renewal = setInterval(() => { void this.options.token(base, connectionSignal).catch(() => {}); }, 15_000);
        }
        await subscribeT3({
          url, signal, cursor: this.cursor,
          threadIds: () => this.watched,
          onDetailRefresh: (refresh) => { this.refreshDetails = refresh; },
          threadChunk: (threadId, values) => {
            const changed = this.updateSubagents(threadId, values);
            if (values) {
              const requests = this.requests.get(threadId) ?? new ThreadRequests();
              requests.update(values);
              this.requests.set(threadId, requests);
              const activity = this.activity.get(threadId) ?? new ThreadActivity();
              activity.update(values);
              this.activity.set(threadId, activity);
              this.detailWaiters.forEach((check) => check());
            } else {
              this.requests.delete(threadId);
              this.activity.delete(threadId);
            }
            if (changed || this.options.operateToken) this.publish(emit, identity, false, false);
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
                  this.voiceProjectRows.clear();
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
              this.updateWatched();
              const pruned = this.pruneSubagents(nowSeconds());
              if (changed || pruned) this.publish(emit, identity, false, baseline);
            }
            if (synchronized) {
              if (this.options.operateToken && !this.operate && allowsCredentials(base)) {
                this.operate = { base, signal: connectionSignal };
                this.refreshOperate();
              }
              env(true);
              backoff = 1000;
              lastFailure = undefined;
            }
          },
        });
      } catch (error) {
        connection.abort();
        this.operate = undefined;
        this.requests.clear();
        if (signal.aborted) break;
        this.watched.clear();
        if ((this.pruneSubagents(nowSeconds()) || this.options.operateToken) && this.environmentId) {
          this.publish(emit, this.environmentId, false, false);
        }
        env(false);
        const message = error instanceof T3ConnectionError || error instanceof CliError
          ? error.message : "T3 runtime or credential file could not be read";
        if (message !== lastFailure) this.options.warn?.(`[${this.id}] ${message}. Retrying.`);
        lastFailure = message;
        await delay(backoff + Math.floor(Math.random() * 250), undefined, { signal }).catch(() => {});
        backoff = Math.min(backoff * 2, 30_000);
      } finally {
        this.contextOnline = false;
        this.activity.clear();
        clearInterval(renewal);
        connection.abort();
        this.operate = undefined;
        this.requests.clear();
      }
    }
  }

  private updateWatched(): void {
    const preferred = new Set([...this.voiceFocus.values()].flatMap((task) => this.targets.get(task)?.id ?? []));
    this.watched = new Set(activeThreadIds(this.threads, this.watched, preferred));
    for (const id of this.requests.keys()) if (!this.watched.has(id)) this.requests.delete(id);
    for (const id of this.activity.keys()) if (!this.watched.has(id)) this.activity.delete(id);
  }

  private putProject(project: Record<string, unknown>) {
    const id = string(project.id);
    if (!id) return;
    const name = string(project.title, "Project");
    this.projects.set(id, name);
    if (project.archivedAt || project.deletedAt) this.voiceProjectRows.delete(id);
    else this.voiceProjectRows.set(id, {
      id, target: opaqueId("p", this.namespace, id, name, string(project.workspaceRoot)),
      name: truncate(name, 32), updated: epochSeconds(project.updatedAt) ?? epochSeconds(project.createdAt) ?? 0,
      model: modelSelection(project.defaultModelSelection),
    });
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
        this.voiceProjectRows.delete(string(item.projectId));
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
      const settings = item.type === "snapshot" ? record(item.config).settings
        : item.type === "settingsUpdated" ? record(item.payload).settings : undefined;
      if (settings !== undefined) this.voiceSettings = voiceDefaults(settings);
      const raw = item.type === "snapshot" ? record(item.config).providers
        : item.type === "providerStatuses" ? record(item.payload).providers
        : undefined;
      if (!Array.isArray(raw)) continue;
      this.voiceProvider = raw.map(providerVoiceDefault).find((selection) => selection !== undefined);
      if (item.type === "snapshot") {
        this.voiceCatalog.clear();
        this.codexDefault = undefined;
      }
      this.providers.clear();
      for (const value of raw) {
        const { instanceId, models, enabled, installed, availability, status } = record(value);
        if (instanceId === "codex") {
          const provider = record(value);
          const preferred = array(models).map(record).find(m => m.isDefault === true && m.isCustom !== true);
          const ready = provider.driver === "codex" && enabled === true && installed !== false &&
            availability !== "unavailable" && status === "ready" && record(provider.auth).status === "authenticated";
          this.codexDefault = ready && string(preferred?.slug)
            ? { instanceId, model: string(preferred?.slug) } : undefined;
        }
        const slugs = array(models).map(model => string(record(model).slug)).filter(Boolean);
        if (typeof instanceId === "string") {
          if (enabled === false || installed === false || availability === "unavailable" || status === "error") {
            this.voiceCatalog.set(instanceId, new Set());
          } else if (slugs.length) {
            this.voiceCatalog.set(instanceId, new Set(slugs));
          } else if (this.voiceCatalog.get(instanceId)?.size === 0) {
            this.voiceCatalog.delete(instanceId);
          }
        }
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
    const tasks = normaliseThreads({
        environmentId: identity, env: this.id, namespace: this.namespace,
        delegatedNamespace: (env) => env === identity ? this.namespace : this.options.delegatedNamespace?.(env),
        projects: this.projects,
        threads: this.threads, providers: this.providers, subagents: this.subagents, now: nowSeconds(),
    });
    this.targets.clear();
    const current = new Set<string>();
    for (const thread of this.threads.values()) {
      this.targets.set(opaqueId("t", this.namespace, thread.id), thread);
      if (thread.request) current.add(opaqueId("r", this.namespace, thread.request.id));
    }
    for (const id of this.answered) if (!current.has(id)) this.answered.delete(id);
    const canRespond = Boolean(this.operate?.credential && (this.options.respondEnabled?.() ?? true));
    for (const { task } of tasks) {
      const thread = this.targets.get(task.id);
      const pending = thread?.request;
      if (!thread || !pending || !task.request || pending.userOnly || this.answered.has(task.request.id)) continue;
      const requests = this.requests.get(thread.id);
      Object.assign(task.request, requests?.presentation(pending.id));
      const options = canRespond ? requests?.choices(pending.id, pending.kind) : undefined;
      if (options?.length) task.request.options = options.map(({ id, label }) => ({ id, label }));
    }
    emit({
      kind: "snapshot", baseline, resync: baseline && !includeQuotas, tasks,
      quotas: includeQuotas ? [...quotaByDriver.values()] : undefined,
    });
  }
}
