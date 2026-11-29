import { array, integer, NOTICE_KINDS, PHASES, record, string } from "./protocol.js";
import type { Env, Notice, Phase, Quota, Task } from "./protocol.js";

export function truncate(value: string, maxBytes: number): string {
  // Strip display control characters before measuring the wire fields.
  const clean = value.replace(/[\u0000-\u001f\u007f-\u009f]/gu, " ");
  if (Buffer.byteLength(clean) <= maxBytes) return clean;
  const ellipsis = "…";
  let remaining = maxBytes - Buffer.byteLength(ellipsis);
  if (remaining < 0) return "";
  let result = "";
  for (const point of clean) {
    remaining -= Buffer.byteLength(point);
    if (remaining < 0) break;
    result += point;
  }
  return result + ellipsis;
}

function choice<T extends string>(input: unknown, values: readonly T[], fallback: T): T {
  return values.find((value) => input === value) ?? fallback;
}

export function boundedTask(value: unknown): Task {
  const raw = record(value);
  const task: Task = {
    id: truncate(string(raw.id), 24),
    env: truncate(string(raw.env), 16),
    project: truncate(string(raw.project), 32),
    title: truncate(string(raw.title), 64),
    phase: choice<Phase>(raw.phase, PHASES, "idle"),
    provider: truncate(string(raw.provider).toLowerCase(), 16),
    model: truncate(string(raw.model), 24),
  };
  if (typeof raw.parent === "string") task.parent = truncate(raw.parent, 24);
  for (const key of ["started", "ended", "children", "limit_reset"] as const) {
    const val = integer(raw[key]);
    if (val !== undefined) task[key] = val;
  }

  const progress = record(raw.progress);
  const done = integer(progress.done);
  const total = integer(progress.total);
  const label = typeof progress.label === "string" ? truncate(progress.label, 32) : undefined;
  if (done !== undefined || total !== undefined || label !== undefined) {
    task.progress = { done, total, label };
  }

  const request = record(raw.request);
  if (typeof request.id === "string") {
    task.request = {
      id: truncate(request.id, 24),
      kind: choice(request.kind, ["approval", "question", "auth"], "approval"),
      summary: truncate(string(request.summary), 96),
      blocking: request.blocking !== false,
    };
    if (typeof request.detail === "string") task.request.detail = truncate(request.detail, 280);
    if (typeof request.context === "string") task.request.context = truncate(request.context, 24);
    const options = array(request.options).slice(0, 4).map(record).flatMap((option) => {
      const id = string(option.id);
      const label = truncate(string(option.label), 16);
      return /^[a-zA-Z0-9_-]{1,24}$/u.test(id) && label ? [{ id, label }] : [];
    });
    if (options.length) task.request.options = options;
  }
  return task;
}

export function boundedQuota(value: unknown): Quota {
  const raw = record(value);
  return {
    provider: truncate(string(raw.provider).toLowerCase(), 16),
    label: truncate(string(raw.label), 24),
    status: choice(raw.status, ["ok", "stale", "unavailable"], "unavailable"),
    checked: integer(raw.checked) ?? 0,
    windows: array(raw.windows).slice(0, 4).map((value) => {
      const window = record(value);
      const used = typeof window.used === "number" && Number.isFinite(window.used) ? window.used : 0;
      return {
        kind: choice(window.kind, ["session", "weekly", "monthly", "other"], "other"),
        label: truncate(string(window.label), 24),
        used: Math.round(Math.min(100, Math.max(0, used))),
        resets: integer(window.resets),
      };
    }),
  };
}

export function boundedEnv(value: unknown): Env {
  const env = record(value);
  return {
    id: truncate(string(env.id), 16),
    name: truncate(string(env.name), 32),
    kind: truncate(string(env.kind), 16),
    online: env.online === true,
  };
}

export function boundedNotice(value: unknown): Notice {
  const notice = record(value);
  return {
    t: "notify",
    id: truncate(string(notice.id), 24),
    task: truncate(string(notice.task), 24),
    level: choice(notice.level, ["info", "attention", "error"], "info"),
    kind: choice(notice.kind, NOTICE_KINDS, "info"),
    title: truncate(string(notice.title), 64),
    text: truncate(string(notice.text), 96),
    at: integer(notice.at) ?? 0,
  };
}
