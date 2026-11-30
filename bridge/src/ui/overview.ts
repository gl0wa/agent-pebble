import { join } from "node:path";
import { codexCommands } from "../adapters/codex-quota.js";
import { PROVIDERS, SOURCES } from "../adapters/standalone/events.js";
import { parseT3Url } from "../adapters/t3/rpc.js";
import { adapterHooksStatus } from "../cli/adapters.js";
import { signingKeyPath } from "../cli/keys.js";
import { t3TokenPath, withPrivateFile } from "../config.js";
import { readConfig } from "../core/config.js";
import { array, integer, record, string } from "../core/protocol.js";
import type { Env, Quota } from "../core/protocol.js";
import { redact } from "../core/redact.js";
import { BridgeUnavailable, controlRequest } from "../device/control.js";
import type { DeviceRegistry } from "../device/registry.js";
import { findExecutable } from "../voice/audio.js";
import { Whisper } from "../voice/whisper.js";
import type { Environment, Overview, Settings } from "./types.js";

function present(path: string): boolean {
  try {
    return withPrivateFile(path, 8192, (_fd, stat) => stat.size > 0);
  } catch {
    return false;
  }
}

export async function controlValue(dir: string, command: "state" | "devices"): Promise<unknown> {
  for await (const value of controlRequest(dir, { command }, AbortSignal.timeout(2000))) return value;
}

export function settings(dir: string): Settings {
  const { device, respond, voice, adapters, quotas } = readConfig(dir);
  return {
    device, respond: respond.enabled,
    voice: { ...voice, ready: new Whisper(dir, voice.model, voice.language).available(),
      whisperInstalled: Boolean(findExecutable("whisper-cli")) },
    adapters: {
      claude: { enabled: adapters.claude, hooks: adapterHooksStatus(dir, "claude") },
      codex: { enabled: adapters.codex, hooks: adapterHooksStatus(dir, "codex") },
    },
    linkedImport: adapters.t3Linked,
    codexAppServer: quotas.codexAppServer ?? null,
    codexAvailable: codexCommands().length > 0,
    signingKey: present(signingKeyPath(dir)),
  };
}

function quotaRows(value: unknown): Quota[] {
  return array(value).slice(0, 8).flatMap((item): Quota[] => {
    const { provider, label, status, checked, windows } = record(item);
    if (status !== "ok" && status !== "stale" && status !== "unavailable") return [];
    return [{
      provider: redact(string(provider)), label: redact(string(label)), status, checked: integer(checked) ?? 0,
      windows: array(windows).slice(0, 4).flatMap((item): Quota["windows"] => {
        const { kind, label, used, resets } = record(item);
        if (kind !== "session" && kind !== "weekly" && kind !== "monthly" && kind !== "other") return [];
        return [{ kind, label: redact(string(label)), used: Math.min(integer(used) ?? 0, 100), resets: integer(resets) }];
      }),
    }];
  });
}

export async function overview(dir: string, registry: DeviceRegistry): Promise<Overview> {
  const config = readConfig(dir);
  const query = (command: "state" | "devices") => controlValue(dir, command).catch((error: unknown) => {
    if (!(error instanceof BridgeUnavailable)) throw error;
    return undefined;
  });
  const [state, rows] = await Promise.all([query("state"), query("devices")]);
  const live = new Map<string, Env>(array(record(state).envs).map((item) => {
    const row = record(item);
    return [string(row.id), { id: string(row.id), name: redact(string(row.name)), kind: redact(string(row.kind)),
      online: row.online === true }];
  }));
  const environments: Environment[] = config.environments.map(({ id, name, kind, url, tokenFile }) => ({
    id, name: redact(name), kind, configured: true, online: live.get(id)?.online ?? false,
    origin: url ? parseT3Url(url).origin : undefined,
    readCredential: present(tokenFile ?? (url ? join(dir, `${id}-token`) : t3TokenPath())),
    operateCredential: present(join(dir, `${url ? id : "t3"}-operate-token`)),
  }));
  for (const provider of PROVIDERS) {
    if (!config.adapters[provider]) continue;
    const { id, name } = SOURCES[provider];
    environments.push({ id, name, kind: provider, configured: false, online: live.get(id)?.online ?? false });
  }
  for (const env of live.values()) {
    if (!environments.some(({ id }) => id === env.id)) environments.push({ ...env, configured: false });
  }
  const deviceStatus = new Map(array(rows).map((item) => [record(item).id, record(item)]));
  const devices = [...registry.read()].map(([id, device]) => {
    const live = deviceStatus.get(id) ?? {};
    const status = record(live.status);
    const legacy = "legacy" in device;
    return {
      id, label: redact(device.label), board: redact(string(live.board, device.board)),
      fw: redact(string(live.fw)) || undefined, grants: device.grants, legacy, linkKey: !legacy, adminKey: !legacy,
      legacyToken: legacy, connected: live.connected === true, lastSeen: integer(live.lastSeen),
      battery: integer(status.batt), charging: status.charging === true,
      rssi: typeof status.rssi === "number" && Number.isSafeInteger(status.rssi) ? status.rssi : undefined,
    };
  });
  return { online: state !== undefined, environments, devices, quotas: quotaRows(record(state).quotas) };
}
