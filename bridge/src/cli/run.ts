import { HomeAssistant, readHomeConfig } from "../voice/home.js";
import { lookupContext } from "../voice/lookup.js";
import { watch } from "node:fs";
import { join, resolve } from "node:path";
import { setTimeout as delay } from "node:timers/promises";
import { parseArgs } from "node:util";
import { CODEX_QUOTA_SOURCE, codexCommands, CodexQuotaSource } from "../adapters/codex-quota.js";
import { ReplayAdapter } from "../adapters/replay.js";
import { StandaloneHooks } from "../adapters/standalone/index.js";
import { T3Adapter } from "../adapters/t3/index.js";
import { credentialReader } from "../adapters/t3/auth.js";
import { CliError, prepareConfig, readPrivateTokenFile, t3TokenPath } from "../config.js";
import { readConfig, settingsForDevice } from "../core/config.js";
import type { EnvironmentConfig } from "../core/config.js";
import { startBrief } from "../core/brief.js";
import { truncate } from "../core/limits.js";
import { DEVICE_PORT } from "../core/protocol.js";
import { StateStore } from "../core/state.js";
import { notifyDeviceAction } from "../device/action-notification.js";
import { LocalControl } from "../device/control.js";
import { storeCrash } from "../device/crashes.js";
import { LEGACY_ID, type DeviceRegistry } from "../device/registry.js";
import { gatewayBind } from "../device/gateway.js";
import { DeviceServer } from "../device/server.js";
import { SelectedSpeech } from "../voice/neural.js";
import { Companion, readCompanionConfig } from "../voice/companion.js";
import { VoiceSessions } from "../voice/session.js";
import { Whisper } from "../voice/whisper.js";

export function onSignals(controller: AbortController): () => void {
  const stop = () => controller.abort();
  process.once("SIGINT", stop);
  process.once("SIGTERM", stop);
  return () => {
    process.off("SIGINT", stop);
    process.off("SIGTERM", stop);
  };
}

interface RunningEnvironment {
  config: EnvironmentConfig;
  adapter: T3Adapter;
  stop: AbortController;
  operateFile?: string;
}

export async function run(dir: string, registry: DeviceRegistry, args: string[], warn: (message: string) => void): Promise<void> {
  const { values } = parseArgs({ args, options: {
    mock: { type: "string" }, loop: { type: "boolean" }, "t3-url": { type: "string" },
    "gateway-listen": { type: "string" }, listen: { type: "string" }, port: { type: "string" }, "no-mdns": { type: "boolean" },
    "legacy-v1": { type: "boolean" }, "legacy-device": { type: "string", multiple: true },
  } });
  if ((values.loop && !values.mock) || (values.mock && values["t3-url"])) {
    throw new CliError("Use --loop with --mock, or run with --t3-url for a T3 environment");
  }
  const gateway = values["gateway-listen"] ?? process.env.PEBBLE_GATEWAY_LISTEN;
  if (gateway !== undefined && gateway !== "tailscale") gatewayBind(gateway);
  const legacy = new Set(values["legacy-device"]);
  if (Boolean(values["legacy-v1"]) !== Boolean(legacy.size) || [...legacy].some((id) => !LEGACY_ID.test(id))) {
    throw new CliError("Use --legacy-v1 with an explicit --legacy-device pebble-xxxx allowlist");
  }
  for (const id of legacy) {
    const entry = registry.read().get(id);
    if (!entry || !("legacy" in entry)) throw new CliError("The legacy allowlist requires registered v1 devices");
  }
  const port = values.port === undefined ? DEVICE_PORT : Number(values.port);
  if ((values.port !== undefined && !/^\d+$/u.test(values.port)) || !Number.isInteger(port) || port > 65535) {
    throw new CliError("Invalid bridge port");
  }

  prepareConfig(dir);
  let config = readConfig(dir);
  let configValid = true;
  const state = new StateStore();
  const active = new Map<string, RunningEnvironment>();
  const jobs = new Set<Promise<void>>();
  const controller = new AbortController();
  const removeSignalHandlers = onSignals(controller);
  const localOperatePath = join(dir, "t3-operate-token");
  const enabled = (feature: "respond" | "voice") => configValid && config[feature].enabled;
  const stillEnabled = (environment: EnvironmentConfig, ...features: ("respond" | "voice")[]) => {
    try {
      const latest = readConfig(dir);
      return features.some((feature) => latest[feature].enabled) &&
        latest.environments.some((entry) => JSON.stringify(entry) === JSON.stringify(environment));
    } catch {
      return false;
    }
  };
  const task = (id: string) => state.task(id);
  const taskEnvironment = (id: string) => active.get(task(id)?.env ?? "");
  const companion = new Companion(() => readCompanionConfig(dir), dir, warn);
  const voice = new VoiceSessions({
    task,
    prepareTask: (id, signal) => taskEnvironment(id)?.adapter.prepareVoiceTask(id, signal) ?? Promise.resolve(true),
    question: (id) => taskEnvironment(id)?.adapter.voiceQuestion(id),
    canAct: (id) => taskEnvironment(id)?.adapter.canVoiceAct(id) === true,
    projects: (id) => {
      const focused = id ? taskEnvironment(id) : undefined;
      const environments = [...active.values()].filter((env) => env !== focused);
      if (focused) environments.unshift(focused);
      const groups = environments.map(({ adapter, config }) => ({
        env: config.id, projects: adapter.voiceProjects(id),
      })).filter(({ projects }) => projects.length);
      return Array.from({ length: 6 }, (_, index) => groups.flatMap(({ env, projects }) => {
        const project = projects[index];
        if (!project) return [];
        if (groups.length === 1) return [project];
        return [{ ...project, name: truncate(`${env}: ${project.name}`, 32) }];
      })).flat().slice(0, 6);
    },
    status: () => ({ tasks: state.observedTasks(), quotas: state.current.quotas }),
    dispatch: (action, text, canSend, signal) => {
      const target = action.intent === "new"
        ? [...active.values()].find(({ adapter }) => adapter.hasVoiceProject(action.project))
        : taskEnvironment(action.task);
      if (!target) return Promise.resolve({ error: action.intent === "new" ? "project expired" : "task unavailable" });
      const allowed = () => enabled("voice") && stillEnabled(target.config, "voice") && canSend();
      return allowed() ? target.adapter.dispatchVoice(action, text, allowed, signal)
        : Promise.resolve({ error: "disabled" });
    },
    lookup: (query, signal) => lookupContext([...active.values()].map(({ adapter }) => adapter), query, signal),
    context: (id, signal) => taskEnvironment(id)?.adapter.voiceContext(id, signal) ?? Promise.resolve(undefined),
    respond: async (input, canSend) => {
      const target = taskEnvironment(input.task);
      if (!target || !enabled("respond") || !stillEnabled(target.config, "respond")) return { error: "disabled" };
      const error = await target.adapter.respond(input, () => enabled("respond") && stillEnabled(target.config, "respond") && canSend());
      return error ? { error } : { text: "Sent" };
    },
  }, new SelectedSpeech(() => config.voice.speaker), warn, notifyDeviceAction, companion, new HomeAssistant(() => readHomeConfig(dir)));
  // PoC: brief prefetch for attention cards.
  const briefTimer = setInterval(() => {
    if (!companion.enabled()) return;
    for (const task of state.observedTasks()) {
      const env = taskEnvironment(task.id);
      if (!env) continue;
      companion.prefetch(task, async () => {
        const controller = new AbortController();
        setTimeout(() => controller.abort(), 4000).unref();
        return env.adapter.voiceContext(task.id, controller.signal, 3500);
      }, { tasks: state.observedTasks(), quotas: state.current.quotas });
    }
  }, 5000);
  briefTimer.unref();
  let voiceKey: string | undefined;
  const configureVoice = () => {
    const key = enabled("voice") ? JSON.stringify(config.voice) : undefined;
    if (voiceKey === key) return;
    voiceKey = key;
    voice.configure(key ? new Whisper(dir, config.voice.model, config.voice.language) : undefined);
  };
  configureVoice();
  const server = new DeviceServer(registry, state, warn, {
    legacy,
    settings: settingsForDevice(config.device),
    notifications: config.notifications,
    crash: (device, frame) => storeCrash(dir, device, frame),
    voice,
    respond: async (input, canSend) => {
      if (!enabled("respond")) return "disabled";
      const env = state.current.tasks.find(({ id }) => id === input.task)?.env;
      const target = env && active.get(env);
      if (!target || !stillEnabled(target.config, "respond")) return "disabled";
      return target.adapter.respond(input, () => enabled("respond") && stillEnabled(target.config, "respond") && canSend());
    },
  });
  const control = new LocalControl(dir, state, server);
  const review = values.mock ? undefined : startBrief(dir, state, () => configValid ? config : undefined,
    () => server.devices().some(device => device.connected), notice => server.publish([notice]), warn);
  const publish = (source: string, event: Parameters<StateStore["apply"]>[1]) => server.publish(state.apply(source, event));
  const standalone = new StandaloneHooks(dir, publish, (source) => server.publish(state.remove(source)));
  let standaloneUpdate = Promise.resolve();
  const refreshStandalone = () => {
    if (values.mock) return;
    const settings = config.adapters;
    standaloneUpdate = standaloneUpdate.then(() => {
      if (!controller.signal.aborted) return standalone.configure(settings);
    }).catch(() => warn("Could not configure the standalone hook listener"));
  };
  const refreshLineage = () => active.forEach(({ adapter }) => adapter.refresh());
  const addJob = (job: Promise<void>) => {
    jobs.add(job);
    void job.then(() => jobs.delete(job), () => jobs.delete(job));
  };

  let codexStop: AbortController | undefined;
  const refreshCodexQuota = () => {
    if (values.mock || controller.signal.aborted) return;
    if (config.quotas.codexAppServer === false) {
      codexStop?.abort();
      server.publish(state.remove(CODEX_QUOTA_SOURCE));
      return;
    }
    if (codexStop) return;
    const commands = codexCommands();
    if (!commands.length) {
      if (config.quotas.codexAppServer) warn("No Codex executable found for quotas");
      return;
    }
    const stop = new AbortController();
    codexStop = stop;
    const source = new CodexQuotaSource({ commands });
    addJob(source.run((quota) => publish(CODEX_QUOTA_SOURCE, { kind: "patch", quotas: [quota] }), stop.signal).catch(() => {
      if (!stop.signal.aborted) warn("Codex quota source stopped unexpectedly");
    }).finally(() => {
      codexStop = undefined;
      if (stop.signal.aborted && config.quotas.codexAppServer !== false) refreshCodexQuota();
    }));
  };

  const reconcile = () => {
    if (values.mock) return;
    const legacyUrl = values["t3-url"];
    const desired = legacyUrl ? [{ id: "t3", name: "T3 Code", kind: "t3" as const, url: legacyUrl }] : config.environments;
    let removed = false;
    for (const [id, running] of active) {
      if (desired.some((env) => JSON.stringify(env) === JSON.stringify(running.config))) continue;
      running.stop.abort();
      active.delete(id);
      server.publish(state.remove(id));
      removed = true;
    }
    if (removed) refreshLineage();
    for (const entry of desired) {
      if (active.has(entry.id)) continue;
      const stop = new AbortController();
      const readPath = entry.tokenFile ?? (entry.url && !legacyUrl ? join(dir, `${entry.id}-token`) : t3TokenPath());
      const operateFile = legacyUrl ? undefined : `${entry.url ? entry.id : "t3"}-operate-token`;
      const operatePath = operateFile && join(dir, operateFile);
      const read = credentialReader(readPath, "orchestration:read");
      const readOperate = operatePath ? credentialReader(operatePath, "orchestration:operate") : undefined;
      const adapter = new T3Adapter({
        ...entry, warn,
        token: async (base, signal) => {
          if ([localOperatePath, operatePath].some((path) => path && resolve(path) === resolve(readPath))) {
            throw new CliError("Subscriptions need a separate read-only T3 credential");
          }
          const credential = await read(base, signal);
          if (typeof credential === "string" && credential === await readPrivateTokenFile(localOperatePath).catch(() => undefined)) {
            throw new CliError("Subscriptions need a separate read-only T3 credential");
          }
          return credential;
        },
        operateToken: readOperate && (async (base, signal) => {
          if (!configValid || !stillEnabled(entry, "respond", "voice")) return undefined;
          const credential = await readOperate(base, signal).catch(() => undefined);
          // Explicit URLs use credentials bound to their origin by env pair.
          return entry.url && typeof credential === "string" ? undefined : credential;
        }),
        respondEnabled: () => enabled("respond"),
        codexFallback: () => enabled("voice") && config.voice.museFallback === "codex",
        delegatedNamespace: (identity) => {
          const matches = [...active.values()].filter(({ adapter }) => adapter.identity === identity);
          return matches.length === 1 ? matches[0]?.adapter.namespace : undefined;
        },
        onIdentity: refreshLineage,
      });
      active.set(entry.id, { config: entry, adapter, stop, operateFile });
      addJob(adapter.run((event) => {
        if (!stop.signal.aborted) publish(entry.id, event);
      }, stop.signal).catch(() => {
        if (!stop.signal.aborted) {
          warn(`[${entry.id}] T3 adapter stopped unexpectedly`);
          publish(entry.id, { kind: "snapshot", envs: [{ id: entry.id, name: entry.name, kind: entry.kind, online: false }] });
        }
      }));
    }
  };
  const refreshCredentials = () => active.forEach(({ adapter }) => adapter.refreshOperate());
  const reload = () => {
    try {
      config = readConfig(dir);
    } catch (error) {
      if (configValid) warn(error instanceof CliError ? error.message : "Could not reload config.json");
      configValid = false;
      configureVoice();
      active.forEach(({ adapter }) => adapter.invalidateOperate());
      return;
    }
    configValid = true;
    configureVoice();
    if (!enabled("respond") && !enabled("voice")) active.forEach(({ adapter }) => adapter.invalidateOperate());
    server.configure(settingsForDevice(config.device), config.notifications);
    reconcile();
    refreshStandalone();
    refreshCodexQuota();
    refreshLineage();
    refreshCredentials();
  };
  let gatewayJob: Promise<void> | undefined;
  let watcher: ReturnType<typeof watch> | undefined;
  let timer: NodeJS.Timeout | undefined;
  let reloadTimer: NodeJS.Timeout | undefined;
  try {
    await control.start();
    const bound = await server.start({ host: values.listen, port, advertise: !values["no-mdns"] });
    if (gateway !== undefined) {
      // VPN interfaces may come up well after login. Keep LAN service available.
      gatewayJob = (async () => {
        let warned = false;
        while (!controller.signal.aborted) {
          try {
            await server.startGateway(gatewayBind(gateway));
            process.stdout.write("Private v2 gateway listener active on port 8790\n");
            return;
          } catch {
            if (!warned) warn("Private gateway unavailable. Check VPN address and TCP 8790. Retrying in 15 seconds.");
            warned = true;
            await delay(15_000, undefined, { signal: controller.signal }).catch(() => {});
          }
        }
      })();
    }
    const stopped = controller.signal.aborted ? Promise.resolve() : new Promise<void>((resolve) =>
      controller.signal.addEventListener("abort", () => resolve(), { once: true }));
    watcher = watch(dir, (_event, name) => {
      if (name === null || name === "devices.json") server.registryChanged();
      active.forEach(({ adapter, operateFile }) => {
        if (operateFile && name === operateFile) {
          adapter.invalidateOperate();
          adapter.refreshOperate();
        }
      });
      if (name !== null && name !== "config.json") return;
      clearTimeout(reloadTimer);
      reloadTimer = setTimeout(reload, 50);
    });
    watcher.on("error", () => warn("Config directory watcher failed"));
    timer = setInterval(refreshCredentials, 15_000);
    refreshStandalone();
    await standaloneUpdate;
    process.stdout.write(`AgentPebble bridge listening on port ${bound}\n`);
    reconcile();
    refreshCodexQuota();
    if (values.mock) {
      const replay = new ReplayAdapter(values.mock, values.loop);
      await Promise.race([stopped, replay.run((event) => publish(replay.id, event), controller.signal).then(() => stopped)]);
    } else {
      await stopped;
    }
  } finally {
    watcher?.close();
    clearTimeout(timer);
    clearTimeout(reloadTimer);
    clearInterval(review);
    controller.abort();
    await gatewayJob;
    codexStop?.abort();
    active.forEach(({ stop }) => stop.abort());
    await Promise.allSettled([standaloneUpdate.then(() => standalone.close()), control.close(), server.close(), ...jobs]);
    removeSignalHandlers();
  }
}
