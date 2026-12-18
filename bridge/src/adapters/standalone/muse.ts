import { record } from "../../core/protocol.js";
import { hashId, parseEvent, projectName } from "./events.js";
import type { HookEvent } from "./events.js";

function runKind(type: unknown): HookEvent["kind"] | undefined {
  switch (type) {
    case "run.lifecycle.started": return "prompt";
    case "run.terminal.completed": return "complete";
    case "run.terminal.failed": return "fail";
    case "run.terminal.cancelled": return "interrupt";
  }
}

export function museEvent(value: unknown, cwd: string, home: string, t3: boolean): HookEvent | undefined {
  const item = record(value);
  const stream = record(item.stream);
  const run = record(record(item.payload).run_stream);
  const kind = runKind(item.payload_type);
  if (!kind || item.schema_version !== 1 || item.payload_schema_version !== 1 ||
      stream.kind !== "session" || run.kind !== "run") return;
  return parseEvent({ provider: "muse", kind, session: hashId(stream.id), turn: hashId(run.id),
    project: projectName(cwd, home), t3, at: performance.timeOrigin + performance.now() });
}

// Keep draining the producer even when the bridge is offline or a single record is too big.
export async function* museRecords(input: AsyncIterable<Buffer>, limit = 4 * 1024 * 1024) {
  const line = Buffer.allocUnsafe(limit);
  let length = 0;
  function decode(): unknown {
    if (length && length <= limit) {
      try { return JSON.parse(line.toString("utf8", 0, length)); } catch { /* malformed record */ }
    }
  }
  for await (const chunk of input) {
    let start = 0;
    while (start < chunk.length) {
      const newline = chunk.indexOf(10, start);
      const end = newline < 0 ? chunk.length : newline;
      if (length + end - start <= limit) chunk.copy(line, length, start, end);
      length += end - start;
      if (newline < 0) break;
      const item = decode();
      if (item) yield item;
      length = 0;
      start = end + 1;
    }
  }
  const last = decode();
  if (last) yield last;
}
