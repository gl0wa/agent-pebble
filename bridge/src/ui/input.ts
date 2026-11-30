import type { IncomingMessage } from "node:http";
import { record } from "../core/protocol.js";
import { UIError } from "./server.js";

export async function body(req: IncomingMessage, type: string, limit: number): Promise<Buffer> {
  if (req.headers["content-type"]?.split(";")[0]?.trim() !== type) {
    throw new UIError(415, "Unexpected request content type.");
  }
  const length = Number(req.headers["content-length"]);
  if (!Number.isSafeInteger(length) || length < 1) throw new UIError(400, "A body with a content length is required.");
  if (length > limit) throw new UIError(413, "The request body is too large.");
  const bytes = Buffer.alloc(length);
  let offset = 0;
  for await (const chunk of req) {
    if (!Buffer.isBuffer(chunk) || offset + chunk.length > length) throw new UIError(400, "Invalid request body.");
    chunk.copy(bytes, offset);
    offset += chunk.length;
  }
  if (offset !== length) throw new UIError(400, "Incomplete request body.");
  return bytes;
}

export function fields(value: unknown, allowed: readonly string[]): Record<string, unknown> {
  const result = record(value);
  if (!value || typeof value !== "object" || Array.isArray(value) ||
      !Object.keys(result).length || Object.keys(result).some((key) => !allowed.includes(key))) {
    throw new UIError(400, "Invalid settings fields.");
  }
  return result;
}

export async function inputs(req: IncomingMessage, allowed: readonly string[]): Promise<Record<string, unknown>> {
  const bytes = await body(req, "application/json", 16 * 1024);
  let value: unknown;
  try {
    value = JSON.parse(new TextDecoder("utf-8", { fatal: true }).decode(bytes));
  } catch {
    throw new UIError(400, "Invalid JSON request.");
  }
  return fields(value, allowed);
}

export function textField(value: unknown): string {
  if (typeof value !== "string") throw new UIError(400, "A text field is missing or invalid.");
  return value;
}

export function boolField(value: unknown): boolean {
  if (typeof value !== "boolean") throw new UIError(400, "A toggle value is missing or invalid.");
  return value;
}
