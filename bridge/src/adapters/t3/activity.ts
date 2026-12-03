// PoC: a bounded, redacted digest of a thread's recent turn items for the voice companion.
import { truncate } from "../../core/limits.js";
import { array, record, string } from "../../core/protocol.js";
import { redact } from "../../core/redact.js";

const KEEP = 40;
const ITEM_BYTES = 420;

function textOf(item: Record<string, unknown>): string {
  for (const key of ["text", "message", "summary", "prompt", "command", "title", "reason", "detail", "content", "output"]) {
    const value = item[key];
    if (typeof value === "string" && value.trim()) return value;
    if (Array.isArray(value)) {
      const joined = value.map((part) => typeof part === "string" ? part : string(record(part).text)).filter(Boolean).join(" ");
      if (joined.trim()) return joined;
    }
  }
  return "";
}

export class ThreadActivity {
  private readonly items = new Map<string, { order: number; line: string }>();
  private order = 0;
  shapes = new Set<string>();
  ready = false;

  update(values: unknown[]): void {
    for (const value of values) {
      const item = record(value);
      if (item.kind === "snapshot") {
        this.items.clear();
        for (const turnItem of array(record(item.projection).turnItems).map(record)) this.put(turnItem);
        this.ready = true;
      } else if (item.kind === "event") {
        const event = record(item.event);
        if (event.type === "turn-item.updated") this.put(record(event.payload));
      }
    }
  }

  private put(item: Record<string, unknown>): void {
    const id = string(item.id) || string(item.itemId) || String(this.order);
    const type = string(item.type) || string(item.kind) || "item";
    if (this.shapes.size < 40) this.shapes.add(`${type}:${Object.keys(item).sort().join(",")}`);
    const text = textOf(item).replace(/\s+/gu, " ").trim();
    if (!text) return;
    const existing = this.items.get(id);
    this.items.set(id, { order: existing?.order ?? this.order++, line: `[${type}] ${truncate(redact(text), ITEM_BYTES)}` });
    if (this.items.size > KEEP * 2) {
      const oldest = [...this.items.entries()].sort((a, b) => a[1].order - b[1].order).slice(0, this.items.size - KEEP);
      for (const [key] of oldest) this.items.delete(key);
    }
  }

  digest(): string {
    return [...this.items.values()].sort((a, b) => a.order - b.order).slice(-KEEP).map(({ line }) => line).join("\n");
  }
}
