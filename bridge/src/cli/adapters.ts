import { randomUUID } from "node:crypto";
import { closeSync, constants, fstatSync, mkdirSync, openSync, readFileSync } from "node:fs";
import { homedir } from "node:os";
import { basename, dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { parseArgs } from "node:util";
import { CLAUDE_NOTIFICATIONS, HOOK_EVENTS, isProvider, SOURCES } from "../adapters/standalone/events.js";
import type { Provider } from "../adapters/standalone/events.js";
import { CliError, stableNodePath, writePrivateFile } from "../config.js";
import { record } from "../core/protocol.js";

const OWNER = " # agentpebble:standalone-v1";

function shellQuote(arg: string): string {
  return "'" + arg.replaceAll("'", "'\\''") + "'";
}

function providerSettings(provider: Provider): string {
  return provider === "claude"
    ? join(process.env.CLAUDE_CONFIG_DIR || join(homedir(), ".claude"), "settings.json")
    : join(process.env.CODEX_HOME || join(homedir(), ".codex"), "hooks.json");
}

function readSettings(path: string): string | undefined {
  let fd: number;
  try {
    fd = openSync(path, constants.O_RDONLY | constants.O_NOFOLLOW | constants.O_NONBLOCK);
  } catch (error) {
    if (record(error).code === "ENOENT") return;
    throw new CliError("Could not safely open the provider settings file");
  }
  try {
    const stat = fstatSync(fd);
    if (!stat.isFile() || stat.uid !== process.getuid?.()) throw new CliError("The provider settings file must be owned by the current user");
    return new TextDecoder("utf-8", { fatal: true, ignoreBOM: true }).decode(readFileSync(fd));
  } finally {
    closeSync(fd);
  }
}

function settingsObject(value: unknown): Record<string, unknown> {
  if (value === null || typeof value !== "object" || Array.isArray(value)) {
    throw new CliError("The provider settings file must contain a JSON object");
  }
  return record(value);
}

function removeOwned(hooks: Record<string, unknown>, provider: Provider): boolean {
  let removed = false;
  for (const [name, groups] of Object.entries(hooks)) {
    if (!Array.isArray(groups)) continue;
    const next = groups.flatMap((group) => {
      const entry = record(group);
      if (!Array.isArray(entry.hooks)) return [group];
      const handlers = entry.hooks.filter((handler) => {
        const { type, command } = record(handler);
        return type !== "command" || typeof command !== "string" ||
          !command.endsWith(OWNER) || !command.includes(` hook ${provider} --config-dir `);
      });
      if (handlers.length === entry.hooks.length) return [group];
      removed = true;
      return handlers.length ? [{ ...entry, hooks: handlers }] : [];
    });
    if (next.length) hooks[name] = next;
    else if (groups.length) delete hooks[name];
  }
  return removed;
}

export function editHooks(path: string, provider: Provider, installCommand: string | undefined, dryRun: boolean): boolean {
  const original = readSettings(path);
  if (original === undefined && installCommand === undefined) return false;
  let value: unknown;
  try {
    value = JSON.parse((original ?? "{}").replace(/^\uFEFF/u, ""));
  } catch {
    throw new CliError("The provider settings file must contain valid JSON");
  }
  const settings = settingsObject(value);
  const before = JSON.stringify(settings);
  if (settings.hooks === undefined && installCommand === undefined) return false;
  const hooks = settings.hooks === undefined ? {} : settingsObject(settings.hooks);
  const removed = removeOwned(hooks, provider);
  if (installCommand === undefined && !removed) return false;

  if (installCommand !== undefined) {
    for (const name of HOOK_EVENTS[provider]) {
      const groups = hooks[name] === undefined ? [] : hooks[name];
      if (!Array.isArray(groups)) throw new CliError("The provider hook groups must be JSON arrays");
      const handler = { type: "command", command: installCommand + OWNER, timeout: 1,
        async: provider === "claude" || name !== "SessionEnd" };
      const matcher = name === "Notification" ? { matcher: CLAUDE_NOTIFICATIONS } : {};
      hooks[name] = [...groups, { ...matcher, hooks: [handler] }];
    }
  }
  if (provider === "claude" && !Object.keys(hooks).length) delete settings.hooks;
  else settings.hooks = hooks;
  if (JSON.stringify(settings) === before) return false;
  if (dryRun) return true;

  mkdirSync(dirname(path), { recursive: true, mode: 0o700 });
  if (readSettings(path) !== original) throw new CliError("The provider settings changed during the hook update. Try again");
  if (original !== undefined) writePrivateFile(`${path}.agentpebble-${randomUUID()}.bak`, original, false);
  writePrivateFile(path, JSON.stringify(settings, null, 2) + "\n", original !== undefined);
  return true;
}

export function adaptersCommand(dir: string, [action, ...args]: string[]): void {
  const { values, positionals: [provider, ...extra] } = parseArgs({
    args, options: { "dry-run": { type: "boolean" } }, allowPositionals: true,
  });
  if ((action !== "install" && action !== "uninstall") || !isProvider(provider) || extra.length) {
    throw new CliError("Use pebble adapters install|uninstall claude|codex [--dry-run]");
  }
  const { changes, settings } = setAdapterHooks(dir, provider, action === "install", values["dry-run"] === true);
  const target = `${SOURCES[provider].name} user ${basename(settings)}`;
  if (!changes) process.stdout.write(`No AgentPebble hook changes needed in ${target}.\n`);
  else if (values["dry-run"]) process.stdout.write(`Would ${action} AgentPebble hooks in ${target}.\n`);
  else process.stdout.write(`${action === "install" ? "Installed" : "Removed"} AgentPebble hooks in ${target}.\n`);
}

export function setAdapterHooks(dir: string, provider: Provider, install: boolean, dryRun = false) {
  const pebble = fileURLToPath(new URL("../../bin/pebble", import.meta.url));
  const command = install ?
    `${shellQuote(stableNodePath())} ${shellQuote(pebble)} hook ${provider} --config-dir ${shellQuote(resolve(dir))}` : undefined;
  const settings = providerSettings(provider);
  const changes = editHooks(settings, provider, command, dryRun);
  return { changes, settings };
}

export function adapterHooksStatus(dir: string, provider: Provider): "installed" | "absent" | "unavailable" {
  try {
    if (!editHooks(providerSettings(provider), provider, undefined, true)) return "absent";
    return setAdapterHooks(dir, provider, true, true).changes ? "unavailable" : "installed";
  } catch {
    return "unavailable";
  }
}
