import { createHash } from "node:crypto";
import type { TaskObservation } from "../adapters/adapter.js";
import { boundedNotice } from "./limits.js";
import type { Notice, Phase } from "./protocol.js";

type NoticeDetails = Pick<Notice, "level" | "kind" | "text"> & { status: string; request?: true };

const notices: Partial<Record<Phase, NoticeDetails>> = {
  waiting_approval: { status: "approval", request: true, level: "attention", kind: "needs_approval", text: "Approval needed" },
  waiting_input: { status: "input", request: true, level: "attention", kind: "needs_input", text: "Input needed" },
  limited: { status: "limited", level: "attention", kind: "limited", text: "Provider rate limit reached" },
  completed: { status: "completed", level: "info", kind: "completed", text: "Task completed" },
  failed: { status: "failed", level: "error", kind: "failed", text: "Task failed" },
};

export function opaqueId(prefix: string, ...parts: string[]): string {
  const hash = createHash("sha256").update(JSON.stringify(parts)).digest("hex");
  return `${prefix}_${hash.slice(0, 22)}`;
}

export class NotificationGate {
  private readonly seen = new Set<string>();

  observe(source: string, observation: TaskObservation, baseline: boolean, now: number): Notice | undefined {
    const { task, requestId, runId } = observation;
    const details = notices[task.phase];
    if (!details) return;

    const { status, request, ...notice } = details;
    const key = request && requestId ? `${status}:${requestId}` : runId ? `${runId}:${status}` : undefined;
    if (!key) return;

    const id = opaqueId("n", source, task.id, key);
    if (this.seen.has(id)) return;
    this.seen.add(id);
    if (this.seen.size > 8192) {
      const oldest = this.seen.values().next().value;
      if (oldest !== undefined) this.seen.delete(oldest);
    }
    if (baseline || task.parent || observation.child || observation.snoozed || observation.quiet) return;

    return boundedNotice({
      t: "notify", id, task: task.id, ...notice, title: task.title, at: now,
    });
  }
}
