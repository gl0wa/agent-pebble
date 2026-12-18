import { join } from "node:path";
import { CliError, prepareConfig, readPrivateFile, writePrivateFile } from "../config.js";
import type { BridgeConfig } from "./config.js";
import { settingsForDevice } from "./config.js";
import { opaqueId } from "./notifications.js";
import type { Notice, Task } from "./protocol.js";
import type { StateStore } from "./state.js";

const MINUTE = 60;
const INTERVAL = 5 * MINUTE;
const file = (dir: string) => join(dir, "brief.enabled");

export function setBrief(dir: string, mode: string): void {
  if (mode !== "on" && mode !== "off") throw new CliError("Use pebble brief [on|off]");
  prepareConfig(dir);
  writePrivateFile(file(dir), mode);
}

export function briefEnabled(dir: string): boolean {
  try { return readPrivateFile(file(dir), 8) === "on"; } catch { return false; }
}

// The local assistant receives counts and fixed suggestions, never adapter-supplied prose.
export function prepareBrief(store: StateStore, now: number) {
  const { envs, quotas } = store.current;
  const tasks = store.briefTasks(now);
  const blocked = tasks.filter(t => blocking(t));
  const failed = tasks.filter(t => t.phase === "failed" && t.ended && now >= t.ended && now - t.ended < 3600);
  const pressure = quotas.filter(q => q.status === "ok" && q.checked <= now && now - q.checked <= 15 * MINUTE &&
    q.windows.some(w => w.used >= 90 && (!w.resets || w.resets > now)));
  const offline = envs.filter(e => !e.online).length;
  const suggestions = [
    ...(blocked.length ? ["Open Tasks and review the blocked requests before starting more work."] : []),
    ...(offline ? ["Check the offline source before relying on its last reported activity."] : []),
    ...(failed.length ? ["Check recent failures for a shared cause before retrying."] : []),
    ...(pressure.length ? ["Check quota reset times and defer optional runs."] : []),
  ];
  return { checked: now, online: envs.length - offline, offline, blocked: blocked.length,
    recentFailures: failed.length, nearLimit: pressure.length, suggestions };
}

function blocking(t: Task): boolean {
  return !!t.request?.blocking && (t.phase === "waiting_input" || t.phase === "waiting_approval");
}

export class BriefReview {
  private pending = new Map<string, number>();
  private seen = new Set<string>();
  private lastCheck = 0;
  private lastAlert = -Infinity;

  review(store: StateStore, config: BridgeConfig, date: Date, connected: boolean): Notice | undefined {
    const now = Math.floor(date.getTime() / 1000);
    if (now - this.lastCheck > 2 * INTERVAL || now < this.lastCheck) this.pending.clear();
    this.lastCheck = now;
    const pending = new Map<string, number>();
    const tasks = store.briefTasks(now).filter(blocking);
    for (const t of tasks) {
      const key = opaqueId("brief", t.id, t.request!.id);
      pending.set(key, this.pending.get(key) ?? now);
    }
    this.pending = pending;
    for (const key of this.seen) if (!pending.has(key)) this.seen.delete(key);
    const { quiet_start: start, quiet_end: end } = settingsForDevice(config.device);
    const minutes = date.getHours() * 60 + date.getMinutes();
    const quiet = start <= end ? minutes >= start && minutes < end : minutes >= start || minutes < end;
    if (!connected || quiet || date.getHours() < 8 || date.getHours() >= 20 ||
        !config.notifications.includes("info") || now - this.lastAlert < 3600) return;
    for (const t of tasks) {
      const key = opaqueId("brief", t.id, t.request!.id);
      const kind = t.phase === "waiting_input" ? "needs_input" : "needs_approval";
      if (this.seen.has(key) || !config.notifications.includes(kind) || now - pending.get(key)! < 15 * MINUTE) continue;
      this.seen.add(key);
      this.lastAlert = now;
      return { t: "notify", id: key, task: t.id, level: "info", kind: "info", at: now,
        title: "Still waiting", text: t.request!.kind === "auth" ? "Sign in on your computer" :
          kind === "needs_input" ? "Open Tasks to answer a question" : "Open Tasks to review a request" };
    }
  }
}

export function startBrief(dir: string, store: StateStore, config: () => BridgeConfig | undefined,
  connected: () => boolean, publish: (notice: Notice) => void, warn: (message: string) => void) {
  let review = new BriefReview();
  const timer = setInterval(() => {
    try {
      const current = config();
      if (!current || !briefEnabled(dir)) {
        review = new BriefReview();
        return;
      }
      const notice = review.review(store, current, new Date(), connected());
      if (notice) publish(notice);
    } catch { warn("Background review skipped"); }
  }, INTERVAL * 1000);
  timer.unref();
  return timer;
}
