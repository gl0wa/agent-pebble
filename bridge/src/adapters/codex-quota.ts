import { spawn } from "node:child_process";
import { accessSync, constants, statSync } from "node:fs";
import { delimiter, dirname, resolve } from "node:path";
import { createInterface } from "node:readline";
import { setTimeout as delay } from "node:timers/promises";
import { BRIDGE_VERSION, integer, nowSeconds, record } from "../core/protocol.js";
import type { Quota } from "../core/protocol.js";

const POLL_MS = 5 * 60_000;
const RPC_TIMEOUT_MS = 30_000;
const RETRY_MAX_MS = 60_000;
const POSITIONS = ["primary", "secondary"] as const;
export const CODEX_QUOTA_SOURCE = "quota:codex";

export function codexCommands(): string[] {
  const candidates = (process.env.PATH ?? "").split(delimiter).filter(Boolean).map((dir) => resolve(dir, "codex"));
  if (process.platform === "darwin") {
    candidates.push("/opt/homebrew/bin/codex", "/usr/local/bin/codex",
      "/Applications/ChatGPT.app/Contents/Resources/codex-cli/bin/codex");
  }
  return [...new Set(candidates)].filter((candidate) => {
    try {
      accessSync(candidate, constants.X_OK);
      return statSync(candidate).isFile();
    } catch {
      return false;
    }
  });
}

function mainBucket(value: unknown): Record<string, unknown> | undefined {
  const payload = record(value);
  const bucket = record(record(payload.rateLimitsByLimitId).codex ?? payload.rateLimits);
  if (bucket.limitId != null && bucket.limitId !== "codex") return;
  return Object.fromEntries(POSITIONS.filter((position) => Object.hasOwn(bucket, position))
    .map((position) => [position, bucket[position]]));
}

function quotaWindows(bucket: Record<string, unknown>): Quota["windows"] {
  const windows: Quota["windows"] = [];
  for (const position of POSITIONS) {
    const { usedPercent, resetsAt, windowDurationMins } = record(bucket[position]);
    if (typeof usedPercent !== "number" || !Number.isFinite(usedPercent)) continue;
    const used = Math.round(Math.min(100, Math.max(0, usedPercent)));
    const resets = integer(resetsAt);
    const duration = integer(windowDurationMins);
    const window = { used, resets: resets !== undefined && resets > 0 ? resets : undefined };
    if (duration === 300) windows.push({ ...window, kind: "session", label: "5h" });
    else if (duration === 10080) windows.push({ ...window, kind: "weekly", label: "Week" });
    else if (duration !== undefined && duration >= 30 * 24 * 60) windows.push({ ...window, kind: "monthly", label: "Month" });
    else windows.push({ ...window, kind: "other", label: duration && duration > 0 ? `${duration}m` : "Usage" });
  }
  return windows;
}

interface Options {
  commands: string[];
  pollMs?: number;
  retryMs?: number;
}

export class CodexQuotaSource {
  private latest?: Quota;

  constructor(private readonly options: Options) {}

  async run(emit: (quota: Quota) => void, signal: AbortSignal): Promise<void> {
    const { commands, retryMs = 1000 } = this.options;
    if (!commands.length) return;
    const publish = (windows?: Quota["windows"]) => {
      if (signal.aborted) return;
      const stale = windows === undefined && this.latest?.windows.length ? this.latest : undefined;
      this.latest = stale ? { ...stale, status: "stale" } : {
        provider: "codex", label: "Codex", checked: nowSeconds(),
        status: windows?.length ? "ok" : "unavailable", windows: windows ?? [],
      };
      emit(this.latest);
    };

    let attemptDelay = retryMs;
    let index = 0;
    while (!signal.aborted) {
      const started = performance.now();
      const initialized = await this.connect(commands[index]!, publish, signal);
      if (signal.aborted) break;
      publish();
      if (performance.now() - started >= RETRY_MAX_MS) attemptDelay = retryMs;
      if (!initialized) index = (index + 1) % commands.length;
      await delay(attemptDelay, undefined, { signal }).catch(() => {});
      attemptDelay = Math.min(attemptDelay * 2, RETRY_MAX_MS);
    }
  }

  private connect(command: string, publish: (windows?: Quota["windows"]) => void, signal: AbortSignal): Promise<boolean> {
    return new Promise((resolveExit) => {
      const child = spawn(command, ["app-server"], {
        stdio: ["pipe", "pipe", "ignore"],
        env: { ...process.env, PATH: [process.env.PATH, dirname(process.execPath)].filter(Boolean).join(delimiter) },
      });
      const stdout = createInterface({ input: child.stdout, crlfDelay: Infinity });
      let initialized = false;
      let closing = false;
      let id = 0;
      let pending: number | undefined;
      let deadline: NodeJS.Timeout | undefined;
      let poll: NodeJS.Timeout | undefined;
      let kill: NodeJS.Timeout | undefined;
      let bucket: Record<string, unknown> = {};
      let updates: Record<string, unknown> = {};

      const stop = () => {
        if (closing) return;
        closing = true;
        clearTimeout(deadline);
        clearInterval(poll);
        child.stdin.end();
        kill = setTimeout(() => {
          child.kill("SIGTERM");
          kill = setTimeout(() => child.kill("SIGKILL"), 1000);
        }, 1000);
      };
      const send = (value: object) => child.stdin.write(JSON.stringify(value) + "\n");
      const request = (method: string, params?: object) => {
        pending = ++id;
        const requestId = id;
        send({ id, method, params });
        deadline = setTimeout(() => {
          if (pending !== requestId) return;
          pending = undefined;
          if (!initialized) stop();
          else if (!Object.keys(updates).length) publish();
        }, RPC_TIMEOUT_MS);
      };
      const read = () => {
        if (pending !== undefined) return;
        updates = {};
        request("account/rateLimits/read");
      };

      child.once("error", stop);
      child.stdin.on("error", stop);
      child.once("close", () => {
        closing = true;
        clearTimeout(deadline);
        clearInterval(poll);
        clearTimeout(kill);
        stdout.close();
        signal.removeEventListener("abort", stop);
        resolveExit(initialized);
      });
      signal.addEventListener("abort", stop, { once: true });

      stdout.on("line", (line) => {
        if (closing) return;
        let message: Record<string, unknown>;
        try { message = record(JSON.parse(line)); } catch { return; }
        if (message.id !== undefined && message.id === pending && message.method === undefined) {
          clearTimeout(deadline);
          pending = undefined;
          if (message.error || !Object.hasOwn(message, "result")) {
            if (initialized && !Object.keys(updates).length) publish();
            else if (!initialized) stop();
          } else if (!initialized) {
            initialized = true;
            send({ method: "initialized" });
            read();
            poll = setInterval(read, this.options.pollMs ?? POLL_MS);
          } else {
            // A notification received during the request is newer than the snapshot it overlays.
            bucket = { ...mainBucket(message.result), ...updates };
            publish(quotaWindows(bucket));
          }
        } else if (initialized && message.id === undefined && message.method === "account/rateLimits/updated") {
          const update = mainBucket(message.params);
          if (!update || !Object.keys(update).length) return;
          bucket = { ...bucket, ...update };
          if (pending !== undefined) updates = { ...updates, ...update };
          publish(quotaWindows(bucket));
        } else if (initialized && message.id === undefined && message.method === "account/updated") {
          bucket = {};
          publish([]);
          clearTimeout(deadline);
          pending = undefined;
          read();
        }
      });

      request("initialize", { clientInfo: { name: "agentpebble", title: "AgentPebble", version: BRIDGE_VERSION } });
    });
  }
}
