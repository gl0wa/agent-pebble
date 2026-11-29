import { readFile } from "node:fs/promises";
import { setTimeout as delay } from "node:timers/promises";
import { boundedEnv, boundedNotice, boundedQuota, boundedTask, truncate } from "../core/limits.js";
import { array, integer, nowSeconds, record, string } from "../core/protocol.js";
import type { AdapterEvent, OrchestratorAdapter, TaskObservation } from "./adapter.js";

interface ReplayEntry { after: number; frame: Record<string, unknown> }

function parseFixture(data: string): ReplayEntry[] {
  const entries: ReplayEntry[] = [];
  for (const [index, line] of data.split(/\r?\n/u).entries()) {
    if (!line.trim()) continue;
    try {
      const item = record(JSON.parse(line));
      const frame = record(item.frame ?? item);
      const after = item.after_ms === undefined ? 0 : integer(item.after_ms);
      if (!string(frame.t) || after === undefined || after > 2 ** 31 - 1) throw new Error();
      entries.push({ after, frame });
    } catch {
      throw new Error(`Invalid replay frame at line ${index + 1}`);
    }
  }
  if (!entries.length) throw new Error("Replay fixture is empty");
  return entries;
}

function observation(value: unknown): TaskObservation {
  const task = boundedTask(value);
  if (task.request) delete task.request.options;
  return { task, updated: task.ended ?? task.started ?? nowSeconds() };
}

export class ReplayAdapter implements OrchestratorAdapter {
  readonly id = "replay";

  constructor(private readonly path: string, private readonly loop = false) {}

  async run(emit: (event: AdapterEvent) => void, signal: AbortSignal): Promise<void> {
    const entries = parseFixture(await readFile(this.path, "utf8"));
    do {
      if (signal.aborted) return;
      const start = nowSeconds();
      const origin = entries.find(({ frame }) => frame.t === "hello" && integer(frame.now) !== undefined);
      const offset = origin ? start - (integer(origin.frame.now) ?? start) : 0;
      const timestamp = (value: number | undefined) => value === undefined ? undefined : Math.max(0, value + offset);
      const taskObservation = (value: unknown) => {
        const result = observation(value);
        result.task.started = timestamp(result.task.started);
        result.task.ended = timestamp(result.task.ended);
        result.task.limit_reset = timestamp(result.task.limit_reset);
        result.updated = result.task.ended ?? result.task.started ?? start;
        return result;
      };
      const quota = (value: unknown) => {
        const result = boundedQuota(value);
        result.checked = timestamp(result.checked) ?? 0;
        for (const window of result.windows) window.resets = timestamp(window.resets);
        return result;
      };
      emit({ kind: "snapshot", tasks: [], quotas: [], envs: [] });
      try {
        for (const { after, frame } of entries) {
          if (after > 0) await delay(after, undefined, { signal });
          if (signal.aborted) return;
          switch (frame.t) {
            case "hello":
              emit({ kind: "snapshot", envs: array(frame.envs).map(boundedEnv) });
              break;
            case "state":
              emit({
                kind: "snapshot",
                resync: true,
                envs: Array.isArray(frame.envs) ? frame.envs.map(boundedEnv) : undefined,
                tasks: array(frame.tasks).map(taskObservation),
                quotas: array(frame.quotas).map(quota),
              });
              break;
            case "task":
              emit({ kind: "patch", tasks: [taskObservation(frame.task)] });
              break;
            case "task.del":
              emit({ kind: "patch", remove: [truncate(string(frame.id), 24)] });
              break;
            case "quota":
              emit({ kind: "patch", quotas: [quota(frame.quota)] });
              break;
            case "notify": {
              const notice = boundedNotice(frame);
              emit({ kind: "notify", notice: { ...notice, at: timestamp(notice.at) ?? start } });
              break;
            }
          }
        }
        if (this.loop) await delay(250, undefined, { signal });
      } catch (error) {
        if (!signal.aborted) throw error;
      }
    } while (this.loop && !signal.aborted);
  }
}
