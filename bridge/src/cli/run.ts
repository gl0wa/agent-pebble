import { watch } from "node:fs";
import { join } from "node:path";
import { parseArgs } from "node:util";
import { ReplayAdapter } from "../adapters/replay.js";
import { StandaloneHooks } from "../adapters/standalone/index.js";
import { T3Adapter } from "../adapters/t3/index.js";
import { CliError, prepareConfig, readT3Token, t3TokenPath } from "../config.js";
import { readConfig, settingsForDevice } from "../core/config.js";
import type { EnvironmentConfig } from "../core/config.js";
import { DEVICE_PORT } from "../core/protocol.js";
import { StateStore } from "../core/state.js";
import { LocalControl } from "../device/control.js";
import { storeCrash } from "../device/crashes.js";
import type { DeviceRegistry } from "../device/registry.js";
import { DeviceServer } from "../device/server.js";
import { LocalSpeech } from "../voice/audio.js";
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
}

export async function run(dir: string, registry: DeviceRegistry, args: string[], warn: (message: string) => void): Promise<void> {
  const { values } = parseArgs({ args, options: {
    mock: { type: "string" }, loop: { type: "boolean" }, "t3-url": { type: "string" },
    listen: { type: "string" }, port: { type: "string" }, "no-mdns": { type: "boolean" },
  } });
  if ((values.loop && !values.mock) || (values.mock && values["t3-url"])) {
    throw new CliError("Use --loop with --mock, or run with --t3-url for a T3 environment");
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
  const localEnvironment = () => [...active.values()].find(({ config }) => !config.url);
  const voice = new VoiceSessions({
    task,
    prepareTask: (id, signal) => taskEnvironment(id)?.adapter.prepareVoiceTask(id, signal) ?? Promise.resolve(true),
    question: (id) => taskEnvironment(id)?.adapter.voiceQuestion(id),
    canAct: (id) => taskEnvironment(id)?.adapter.canVoiceAct(id) === true,
    projects: (id) => localEnvironment()?.adapter.voiceProjects(id) ?? [],
    status: () => ({ tasks: state.observedTasks(), quotas: state.current.quotas }),
    dispatch: (action, text, canSend, signal) => {
      const target = action.intent === "new" ? localEnvironment() : taskEnvironment(action.task);
      const allowed = () => Boolean(target && enabled("voice") && stillEnabled(target.config, "voice") && canSend());
      return target && allowed() ? target.adapter.dispatchVoice(action, text, allowed, signal)
        : Promise.resolve({ error: "disabled" });
    },
  }, new LocalSpeech(), warn);
  let voiceKey: string | undefined;
  const configureVoice = () => {
    const key = enabled("voice") ? JSON.stringify(config.voice) : undefined;
    if (voiceKey === key) return;
    voiceKey = key;
    voice.configure(key ? new Whisper(dir, config.voice.model, config.voice.language) : undefined);
  };
  configureVoice();
  const server = new DeviceServer(registry, state, warn, {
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
      const readOperate = () => readT3Token(localOperatePath).catch(() => undefined);
      const adapter = new T3Adapter({
        ...entry, warn,
        token: async () => {
          const token = await readT3Token(readPath);
          if (readPath === localOperatePath || token === await readOperate()) {
            throw new CliError("Subscriptions need a separate read-only T3 credential");
          }
          return token;
        },
        operateToken: entry.url ? undefined : () =>
          configValid && stillEnabled(entry, "respond", "voice") ? readOperate() : Promise.resolve(undefined),
        respondEnabled: () => enabled("respond"),
        delegatedNamespace: (identity) => {
          const matches = [...active.values()].filter(({ adapter }) => adapter.identity === identity);
          return matches.length === 1 ? matches[0]?.adapter.namespace : undefined;
        },
        onIdentity: refreshLineage,
      });
      active.set(entry.id, { config: entry, adapter, stop });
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
    refreshLineage();
    refreshCredentials();
  };
  let watcher: ReturnType<typeof watch> | undefined;
  let timer: NodeJS.Timeout | undefined;
  let reloadTimer: NodeJS.Timeout | undefined;
  try {
    await control.start();
    const bound = await server.start({ host: values.listen, port, advertise: !values["no-mdns"] });
    const stopped = controller.signal.aborted ? Promise.resolve() : new Promise<void>((resolve) =>
      controller.signal.addEventListener("abort", () => resolve(), { once: true }));
    watcher = watch(dir, (_event, name) => {
      if (name === "t3-operate-token") {
        active.forEach(({ adapter }) => adapter.invalidateOperate());
        refreshCredentials();
      }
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
    controller.abort();
    active.forEach(({ stop }) => stop.abort());
    await Promise.allSettled([standaloneUpdate.then(() => standalone.close()), control.close(), server.close(), ...jobs]);
    removeSignalHandlers();
  }
}
