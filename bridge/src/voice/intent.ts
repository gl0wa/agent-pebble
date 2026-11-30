import type { Quota, Task, VoiceIntent, VoiceMode } from "../core/protocol.js";

export function resolveIntent(mode: VoiceMode, text: string, focused: boolean, freeText: boolean): VoiceIntent {
  if (mode !== "auto") return mode;
  if (focused) return freeText ? "answer" : "reply";
  return /^(?:new\s+task|start)\b/iu.test(text.trimStart()) ? "new" : "status";
}

interface StatusState {
  tasks: readonly Task[];
  quotas: readonly Quota[];
}

function taskSummary(tasks: readonly Task[], singular: string, plural: string, empty: string): string {
  if (!tasks.length) return empty;
  const names = tasks.slice(0, 3).map(({ title }) => title || "Untitled");
  const more = tasks.length - names.length;
  if (more) names.push(`${more} more`);
  return `${tasks.length === 1 ? singular : `${tasks.length} tasks ${plural}`}. ${names.join(", ")}.`;
}

function quotaSummary(quotas: readonly Quota[]): string {
  if (!quotas.length) return "No matching quota data is available.";
  return quotas.slice(0, 3).map(({ label, status, windows }) => {
    if (status === "unavailable" || !windows.length) return `${label} quota is unavailable.`;
    const left = windows.map((window) => `${100 - window.used} percent left for ${window.label}`).join(", ");
    return `${label} has ${left}.${status === "stale" ? " This data may be out of date." : ""}`;
  }).join(" ");
}

export function statusReply(text: string, { tasks, quotas }: StatusState): string {
  const words = new Set(text.toLowerCase().match(/[\p{L}\p{N}]+/gu) ?? []);
  const matchingQuotas = quotas.filter(({ provider, label }) =>
    words.has(provider.toLowerCase()) || words.has(label.toLowerCase()));
  if (/\b(?:quota|usage|limits?|remaining|how much|percent|left)\b/iu.test(text)) {
    const knownProvider = tasks.some(({ provider }) => words.has(provider)) ||
      ["claude", "codex", "opencode", "antigravity", "muse"].some((provider) => words.has(provider));
    return quotaSummary(matchingQuotas.length || knownProvider ? matchingQuotas : quotas);
  }
  const attention = tasks.filter(({ phase }) => phase === "waiting_approval" || phase === "waiting_input");
  const running = tasks.filter(({ phase }) => phase === "running" || phase === "starting");
  if (/\b(?:needs?|waiting|attention|approve|approval|questions?|input)\b/iu.test(text)) {
    return taskSummary(attention, "One task needs attention", "need attention", "No tasks need your attention.");
  }
  if (/\b(?:running|active|working|in progress)\b/iu.test(text)) {
    return taskSummary(running, "One task is running", "are running", "No tasks are running.");
  }
  const needs = attention.length === 1 ? "One task needs attention" : `${attention.length} tasks need attention`;
  const activity = running.length === 1 ? "one task is running" : `${running.length} tasks are running`;
  return `${needs} and ${activity}.`;
}
