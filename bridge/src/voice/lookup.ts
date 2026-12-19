import { truncate } from "../core/limits.js";
import { redact } from "../core/redact.js";

export interface ContextEntry { id: string; env: string; environmentName?: string; projectId: string; project: string; title: string }
export interface ContextSource {
  contextCatalog(): ContextEntry[];
  voiceContext(id: string, signal: AbortSignal, waitMs?: number): Promise<string | undefined>;
}
export interface ContextQuery { text: string; environment?: string }
export interface ContextResult { kind: "context" | "ambiguous" | "unavailable"; text: string }
const words = (value: string) => value.toLocaleLowerCase().replace(/[^\p{L}\p{N}]+/gu, " ").trim();
const includes = (text: string, name: string) => words(name).length > 1 && ` ${words(text)} `.includes(` ${words(name)} `);

/** Read-only lookup over the current shell catalog; never changes the device's focused target. */
export async function lookupContext(sources: readonly ContextSource[], query: ContextQuery, signal: AbortSignal): Promise<ContextResult> {
  if (signal.aborted) return { kind: "unavailable", text: "Context lookup cancelled." };
  const text = query.text.toLocaleLowerCase();
  const rows = sources.flatMap(source => source.contextCatalog().slice(0, 256).map(entry => ({ source, entry })));
  let matches = rows.filter(({ entry: e }) => (!query.environment || e.env === query.environment) &&
    (includes(text, e.project) || includes(text, e.title)));
  const namedEnvs = new Set(matches.filter(({ entry }) => (includes(text, entry.env) || Boolean(entry.environmentName && includes(text, entry.environmentName)))).map(({ entry }) => entry.env));
  if (namedEnvs.size) matches = matches.filter(({ entry }) => namedEnvs.has(entry.env));
  const namedThreads = matches.filter(({ entry }) => includes(text, entry.title));
  if (namedThreads.length) matches = namedThreads;
  const projects = new Set(matches.map(({ entry: e }) => JSON.stringify([e.env, e.projectId])));
  if (projects.size > 1) return { kind: "ambiguous", text: truncate(`Which project? ${[...new Set(matches.map(({ entry: e }) => `${redact(e.environmentName ?? e.env)}: ${redact(e.project)}`))].slice(0, 6).join(", ")}. Use an environment and thread title if names repeat.`, 600) };
  if (!matches.length) return { kind: "unavailable", text: "No named project or thread matched the available T3 shell catalog. Older or archived threads may be absent; full history search is unavailable." };
  const selected = matches.slice(0, 3);
  const parts = await Promise.all(selected.map(async ({ source, entry }) => {
    const controller = new AbortController();
    const combined = AbortSignal.any([signal, controller.signal]);
    const timer = setTimeout(() => controller.abort(), 2000);
    try {
      const digest = await Promise.race([source.voiceContext(entry.id, combined, 1800), new Promise<undefined>(resolve => combined.addEventListener("abort", () => resolve(undefined), { once: true }))]);
      return `${redact(entry.environmentName ?? entry.env)} / ${redact(entry.project)} / ${redact(entry.title)}: ${truncate(digest ?? "Recent activity unavailable.", 1500)}`;
    } catch { return "Recent activity unavailable."; }
    finally { clearTimeout(timer); controller.abort(); }
  }));
  return { kind: "context", text: `Partial recent activity only, at most three threads; not full conversation history. ${matches.length > 3 ? "Additional matches omitted. " : ""}${parts.join("\n")}` };
}
