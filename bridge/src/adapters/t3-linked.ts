import { createHash } from "node:crypto";
import { join, resolve } from "node:path";
import WebSocket from "ws";
import { CliError, t3TokenPath } from "../config.js";
import { readConfig, saveConfig, validateConfig } from "../core/config.js";
import type { EnvironmentConfig } from "../core/config.js";
import { array, record, string } from "../core/protocol.js";
import { allowsCredentials, isLoopback, pairT3, saveCredential, T3_TIMEOUT_MS } from "./t3/auth.js";
import type { T3Scope } from "./t3/auth.js";
import { describeT3, parseT3Url, sessionScopes, ticketUrl } from "./t3/rpc.js";

export function linkedSetupScopes(operate: boolean): string[] {
  return ["access:read", "access:write", "orchestration:read", ...(operate ? ["orchestration:operate"] : [])];
}

async function linkedRpc(base: URL, token: string, tag: string, payload: object): Promise<unknown> {
  const url = await ticketUrl(base, token, AbortSignal.timeout(T3_TIMEOUT_MS));
  return new Promise((resolve, reject) => {
    const socket = new WebSocket(url, { handshakeTimeout: T3_TIMEOUT_MS, maxPayload: 1024 * 1024 });
    let settled = false;
    const finish = (error: boolean, value?: unknown) => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      if (error) reject(new CliError("T3 linked-environment RPC failed"));
      else resolve(value);
      socket.terminate();
    };
    // T3 can spend 10 seconds resolving a route and another 10 minting the grant there.
    const timer = setTimeout(() => finish(true), tag === "peerLinks.pairClient" ? 25_000 : T3_TIMEOUT_MS);
    socket.on("error", () => finish(true));
    socket.once("close", () => finish(true));
    socket.once("open", () => {
      socket.send(JSON.stringify({ _tag: "Request", id: "1", headers: [], tag, payload }));
    });
    socket.on("message", (data, binary) => {
      try {
        if (binary) throw new Error();
        const frame = record(JSON.parse(data.toString()));
        if (frame._tag === "Defect" || frame._tag === "ClientProtocolError") throw new Error();
        if (frame._tag !== "Exit" || frame.requestId !== "1") return;
        const exit = record(frame.exit);
        finish(exit._tag !== "Success", exit.value);
      } catch {
        finish(true);
      }
    });
  });
}

function httpsOrigins(value: unknown): string[] {
  const urls = array(value).flatMap((entry) => {
    if (typeof entry !== "string" || /[\s?#]/u.test(entry)) return [];
    const url = URL.parse(entry);
    return url?.protocol === "https:" && !url.username && !url.password &&
      url.pathname === "/" ? [url.origin] : [];
  });
  return [...new Set(urls)];
}

function displayName(label: unknown, fallback: string): string {
  const clean = string(label).replace(/[\p{Cc}]/gu, "").trim();
  let name = "";
  for (const char of clean) {
    if (Buffer.byteLength(name + char) > 32) break;
    name += char;
  }
  return name.trim() || fallback;
}

function checkedConfig(dir: string) {
  const config = readConfig(dir);
  if (!config.adapters.t3Linked) throw new CliError("Enable adapters.t3Linked to import linked T3 environments");
  return config;
}

function planImport(dir: string, entry: EnvironmentConfig, scope: T3Scope) {
  const config = checkedConfig(dir);
  const existing = config.environments.find((env) => env.id === entry.id);
  if (existing && (existing.tokenFile || existing.url !== entry.url)) {
    throw new CliError("An imported environment conflicts with an existing configuration entry");
  }
  if (config.environments.some((env) =>
    env !== existing && env.url && parseT3Url(env.url).origin === entry.url)) return undefined;
  const path = resolve(dir, `${entry.id}${scope === "orchestration:operate" ? "-operate" : ""}-token`);
  if (config.environments.some((env) => {
    if (env === existing) return false;
    const read = env.tokenFile ?? (env.url ? join(dir, `${env.id}-token`) : t3TokenPath());
    const operate = join(dir, `${env.url ? env.id : "t3"}-operate-token`);
    return resolve(read) === path || resolve(operate) === path;
  })) throw new CliError("A linked T3 credential path is already in use");
  if (!existing) config.environments.push(entry);
  return { path, config: validateConfig(config), added: !existing };
}

export interface LinkedImportResult {
  imported: number;
  skipped: number;
  failed: number;
  operateFailed: number;
}

/** Explicit setup only. The daemon uses normal T3 adapters with the resulting scoped sessions. */
export async function importLinkedT3(dir: string, base: URL, token: string, operate: boolean): Promise<LinkedImportResult> {
  checkedConfig(dir);
  if (!isLoopback(base) || !allowsCredentials(base)) throw new CliError("Linked import needs the local T3 server");
  const signal = AbortSignal.timeout(T3_TIMEOUT_MS);
  const localId = await describeT3(base, signal);
  const scopes = await sessionScopes(base, token, signal);
  const expected = linkedSetupScopes(operate);
  if (scopes.length !== expected.length || expected.some((scope) => !scopes.includes(scope))) {
    throw new CliError("T3 did not grant the requested linked-setup scopes");
  }
  const result = record(await linkedRpc(base, token, "peerLinks.list", {}));
  if (!Array.isArray(result.links)) throw new CliError("T3 returned an invalid linked environment list");

  const counts: LinkedImportResult = { imported: 0, skipped: 0, failed: 0, operateFailed: 0 };
  const seen = new Set<string>();
  for (const value of result.links) {
    const link = record(value);
    const environmentId = string(link.environmentId);
    if (!environmentId || environmentId.length > 256 || environmentId === localId || seen.has(environmentId)) {
      counts.skipped++;
      continue;
    }
    seen.add(environmentId);
    if (link.access !== "full-access" || link.status !== "reachable") {
      counts.skipped++;
      continue;
    }
    const id = `t3-${createHash("sha256").update(environmentId).digest("hex").slice(0, 13)}`;
    try {
      let target: URL | undefined;
      for (const origin of httpsOrigins(link.urls)) {
        const candidate = new URL(origin);
        const identity = await describeT3(candidate, AbortSignal.timeout(T3_TIMEOUT_MS)).catch(() => undefined);
        if (identity === environmentId) {
          target = candidate;
          break;
        }
      }
      if (!target) throw new CliError("No reachable HTTPS route matches the linked T3 environment");
      const entry: EnvironmentConfig = { id, name: displayName(link.label, id), kind: "t3", url: target.origin };
      const importScope = async (scope: T3Scope, route: URL) => {
        if (!planImport(dir, entry, scope)) return false;
        const pairing = record(await linkedRpc(base, token, "peerLinks.pairClient", { environmentId }));
        const code = string(pairing.credential);
        if (pairing.type !== "credential" || pairing.environmentId !== environmentId || !code ||
            code.length > 4096 || /[\s\p{Cc}]/u.test(code) || !httpsOrigins(pairing.urls).includes(route.origin) ||
            await describeT3(route, AbortSignal.timeout(T3_TIMEOUT_MS)) !== environmentId) {
          throw new CliError("T3 did not provide a pairing for the verified linked environment");
        }
        const credential = await pairT3(route, scope, code);
        if (!credential.privateKey) throw new CliError("Linked T3 import requires a proof-bound credential");
        const plan = planImport(dir, entry, scope);
        if (!plan) return false;
        saveCredential(plan.path, credential);
        if (plan.added) saveConfig(dir, plan.config);
        return true;
      };
      if (!await importScope("orchestration:read", target)) {
        counts.skipped++;
        continue;
      }
      counts.imported++;
      if (operate) {
        try {
          if (!await importScope("orchestration:operate", target)) counts.operateFailed++;
        } catch {
          counts.operateFailed++;
        }
      }
    } catch {
      counts.failed++;
    }
  }
  return counts;
}
