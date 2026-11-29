import { resolve } from "node:path";
import { parseArgs } from "node:util";
import { codexCommands } from "../adapters/codex-quota.js";
import { PROVIDERS, SOURCES } from "../adapters/standalone/events.js";
import { CliError } from "../config.js";
import { configPath, readConfig, saveConfig } from "../core/config.js";
import { record } from "../core/protocol.js";
import { BridgeUnavailable, controlRequest } from "../device/control.js";

export async function configCommand(dir: string, [command, ...args]: string[], print: (value: unknown) => void): Promise<void> {
  const [key, raw, ...extra] = parseArgs({ args, allowPositionals: true }).positionals;
  if (command === "path" && key === undefined) {
    process.stdout.write(configPath(dir) + "\n");
    return;
  }
  if ((command !== "get" && command !== "set") || extra.length || (command === "get" && raw !== undefined) ||
      (command === "set" && (key === undefined || raw === undefined))) {
    throw new CliError("Use pebble config get [key], config set <key> <value>, or config path");
  }
  const config = readConfig(dir);
  if (command === "get") config.quotas.codexAppServer ??= codexCommands().length > 0;
  if (key === undefined) {
    print(config);
    return;
  }
  const [section, field, ...rest] = key.split(".");
  const root = record(config);
  if (!section || !Object.hasOwn(root, section) || rest.length ||
      (field !== undefined && !Object.hasOwn(record(root[section]), field))) {
    throw new CliError("Unknown config key");
  }
  const target = field === undefined ? root : record(root[section]);
  const property = field ?? section;
  if (command === "get") print(target[property]);
  else {
    let value: unknown = raw;
    try { value = JSON.parse(raw!); } catch { /* Plain strings are accepted for HH:MM. */ }
    target[property] = value;
    saveConfig(dir, config);
  }
}

export async function envCommand(dir: string, [command, ...args]: string[], print: (value: unknown) => void): Promise<void> {
  const { values, positionals: [id, ...extra] } = parseArgs({
    args, allowPositionals: true, options: { url: { type: "string" }, "token-file": { type: "string" } },
  });
  if (command !== "add" && (values.url !== undefined || values["token-file"] !== undefined)) {
    throw new CliError("Use --url and --token-file with pebble env add");
  }
  const config = readConfig(dir);
  if (command === "list" && !id) {
    const online = new Map<unknown, boolean>();
    try {
      for await (const result of controlRequest(dir, { command: "state" })) {
        const envs = record(result).envs;
        if (Array.isArray(envs)) for (const env of envs) online.set(record(env).id, record(env).online === true);
      }
    } catch (error) {
      if (!(error instanceof BridgeUnavailable)) throw error;
    }
    const standalone = PROVIDERS.filter((provider) => config.adapters[provider]).map((provider) => {
      const env = SOURCES[provider];
      return { ...env, kind: env.id };
    });
    print([...config.environments, ...standalone].map((env) => ({ ...env, online: online.get(env.id) ?? false })));
  } else if (command === "add" && id && !extra.length && values.url) {
    config.environments.push({
      id, name: id, kind: "t3", url: values.url,
      tokenFile: values["token-file"] ? resolve(values["token-file"]) : undefined,
    });
    saveConfig(dir, config);
  } else if (command === "remove" && id && !extra.length) {
    if (!config.environments.some((env) => env.id === id)) throw new CliError("Environment was not found");
    config.environments = config.environments.filter((env) => env.id !== id);
    saveConfig(dir, config);
  } else throw new CliError("Use pebble env add <id> --url <url> [--token-file <path>], env remove <id>, or env list");
}
