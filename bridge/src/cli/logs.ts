import { parseArgs } from "node:util";
import { CliError } from "../config.js";
import { nowSeconds } from "../core/protocol.js";
import { controlRequest } from "../device/control.js";
import { DEVICE_ID } from "../device/registry.js";
import { LOG_LEVELS } from "../device/server.js";
import type { DeviceLog } from "../device/server.js";
import { onSignals } from "./run.js";

const LEVELS: Record<string, string> = {
  verbose: "V", debug: "D", info: "I", warn: "W", warning: "W", error: "E",
};
const COLORS: Record<string, number> = { V: 90, D: 36, I: 32, W: 33, E: 31 };

function parseSince(input: string): number {
  const relative = /^(\d+)([smhd])$/u.exec(input);
  const units: Record<string, number> = { s: 1, m: 60, h: 3600, d: 86400 };
  const value = relative ? Math.max(0, nowSeconds() - Number(relative[1]) * units[relative[2]!]!)
    : /^\d+$/u.test(input) ? Number(input) : Math.floor(Date.parse(input) / 1000);
  if (!Number.isSafeInteger(value) || value < 0) throw new CliError("Use --since with a duration such as 5m, Unix seconds, or an ISO timestamp");
  return value;
}

export async function deviceLogs(dir: string, args: string[]): Promise<void> {
  const { values, positionals: [device, ...extra] } = parseArgs({ args, allowPositionals: true, options: {
    level: { type: "string" }, tag: { type: "string" }, since: { type: "string" }, color: { type: "boolean" },
  } });
  if (!device || !DEVICE_ID.test(device) || extra.length) throw new CliError("Logs require one registered device ID");
  const level = values.level === undefined ? undefined
    : LEVELS[values.level.toLowerCase()] ?? values.level.toUpperCase();
  if (level !== undefined && !LOG_LEVELS.includes(level)) throw new CliError("Use --level V, D, I, W or E");
  const since = values.since === undefined ? undefined : parseSince(values.since);
  const pretty = values.color || process.stdout.isTTY;
  const color = values.color || (process.stdout.isTTY && process.env.NO_COLOR === undefined);
  const controller = new AbortController();
  const removeSignals = onSignals(controller);
  try {
    for await (const result of controlRequest(dir, { command: "logs", device, level, tag: values.tag, since }, controller.signal)) {
      const log = result as DeviceLog;
      if (pretty) {
        const time = new Date(log.at * 1000).toISOString();
        const line = `${time} ${log.lvl} ${log.tag} ${log.msg}`;
        process.stdout.write(color ? `\x1b[${COLORS[log.lvl]}m${line}\x1b[0m\n` : line + "\n");
      } else process.stdout.write(JSON.stringify(log) + "\n");
    }
  } finally {
    removeSignals();
  }
}
