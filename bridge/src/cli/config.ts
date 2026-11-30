import { readFile } from "node:fs/promises";
import { join, resolve } from "node:path";
import { parseArgs } from "node:util";
import { codexCommands } from "../adapters/codex-quota.js";
import { PROVIDERS, SOURCES } from "../adapters/standalone/events.js";
import { importLinkedT3, linkedSetupScopes } from "../adapters/t3-linked.js";
import { allowsCredentials, isLoopback, pairT3, saveCredential } from "../adapters/t3/auth.js";
import { parseT3Url, resolveT3Url } from "../adapters/t3/rpc.js";
import { CliError, prepareConfig, t3TokenPath } from "../config.js";
import { configPath, readConfig, saveConfig, validateConfig } from "../core/config.js";
import { record } from "../core/protocol.js";
import { BridgeUnavailable, controlRequest } from "../device/control.js";
import { readHiddenLine } from "./secret.js";
import { issueT3Session } from "./t3-login.js";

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
  if (command === "import-linked") {
    const { values } = parseArgs({ args, options: { operate: { type: "boolean" } } });
    const result = await importLinkedEnvironments(dir, values.operate === true);
    print(result);
    if (result.failed || result.operateFailed) throw new CliError("Some linked environments could not be paired");
    return;
  }
  if (command === "pair") {
    await pairEnvironment(dir, args);
    return;
  }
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
    removeEnvironment(dir, id);
  } else throw new CliError("Use pebble env add <id> --url <url> [--token-file <path>], env remove <id>, or env list");
}

export async function importLinkedEnvironments(dir: string, operate: boolean) {
  if (!readConfig(dir).adapters.t3Linked) throw new CliError("Enable adapters.t3Linked to import linked T3 environments");
  const base = await resolveT3Url().catch(() => { throw new CliError("Could not locate the local T3 server"); });
  if (!isLoopback(base)) throw new CliError("Linked import needs the local T3 server");
  const token = await issueT3Session(linkedSetupScopes(operate), "agent-pebble-linked-setup", "5m");
  return importLinkedT3(dir, base, token, operate);
}

export function removeEnvironment(dir: string, id: string): void {
  const config = readConfig(dir);
  if (!config.environments.some((env) => env.id === id)) throw new CliError("Environment was not found");
  config.environments = config.environments.filter((env) => env.id !== id);
  saveConfig(dir, config);
}

async function pairEnvironment(dir: string, args: string[]): Promise<void> {
  const { values, positionals: [id, ...extra] } = parseArgs({ args, allowPositionals: true, options: {
    url: { type: "string" }, scope: { type: "string" }, name: { type: "string" }, "code-file": { type: "string" },
  } });
  const scope = values.scope ?? "read";
  if (!id || extra.length || !values.url || (scope !== "read" && scope !== "operate")) {
    throw new CliError("Use pebble env pair <id> --url <url> [--scope read|operate] [--name <name>] [--code-file <path>]");
  }
  await pairEnvironmentWithCode(dir, { id, url: values.url, name: values.name, scope }, async () => {
    const filename = values["code-file"];
    return filename === undefined
      ? readHiddenLine("Enter the single-use T3 pairing code:", "Use a terminal or provide --code-file <path>")
      : readFile(filename, "utf8").catch(() => { throw new CliError("Could not read the T3 pairing code file"); });
  });
  process.stdout.write(`Paired ${id} with ${scope} scope.\n`);
}

export async function pairEnvironmentWithCode(dir: string, { id, url, name, scope }: {
  id: string; url: string; name?: string; scope: "read" | "operate";
}, readCode: () => string | Promise<string>): Promise<void> {
  const base = URL.parse(url);
  if (!base || !allowsCredentials(base) || base.username || base.password || base.pathname !== "/" ||
      /[\s?#]/u.test(url)) {
    throw new CliError("Use a T3 HTTPS origin or a loopback HTTP origin");
  }
  const path = resolve(dir, `${id}${scope === "operate" ? "-operate" : ""}-token`);
  const updatedConfig = () => {
    const config = readConfig(dir);
    const existing = config.environments.find((env) => env.id === id);
    if (existing && (!existing.url || parseT3Url(existing.url).origin !== base.origin)) {
      throw new CliError("Environment ID is already configured for a different T3 origin. Use a different ID.");
    }
    for (const other of config.environments) {
      if (other === existing) continue;
      const read = other.tokenFile ?? (other.url ? join(dir, `${other.id}-token`) : t3TokenPath());
      const operate = join(dir, `${other.url ? other.id : "t3"}-operate-token`);
      if (resolve(read) === path || resolve(operate) === path) {
        throw new CliError("The pairing credential path is already used by another environment. Use a different ID.");
      }
    }
    const entry = { id, name: name ?? existing?.name ?? id, kind: "t3" as const, url: base.origin,
      tokenFile: scope === "operate" ? existing?.tokenFile : undefined };
    config.environments = existing ? config.environments.map((env) => env.id === id ? entry : env)
      : [...config.environments, entry];
    return validateConfig(config);
  };
  updatedConfig();
  const code = (await readCode()).trim();
  if (!code || code.length > 4096 || /[\s\p{Cc}]/u.test(code)) throw new CliError("Expected one T3 pairing code");
  prepareConfig(dir);
  const credential = await pairT3(base, `orchestration:${scope}`, code);
  const config = updatedConfig();
  saveCredential(path, credential);
  saveConfig(dir, config);
}
