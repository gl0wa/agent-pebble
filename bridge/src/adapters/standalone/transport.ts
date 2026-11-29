import { createHmac, randomBytes } from "node:crypto";
import { closeSync, constants, fstatSync, openSync, readSync } from "node:fs";
import { join } from "node:path";
import { CliError, writePrivateFile } from "../../config.js";
import { record } from "../../core/protocol.js";

export const HOOK_PATH = "/hook";
export const SIGNATURE_HEADER = "x-pebble-signature";
export const LOOPBACK = "127.0.0.1";
export const MAX_EVENT_BYTES = 2048;
export const HEX_SECRET = /^[0-9a-f]{64}$/u;
export const endpointPath = (dir: string) => join(dir, "hook-endpoint.json");
const secretPath = (dir: string) => join(dir, "hook-secret");

interface Endpoint {
  port: number;
  dedupT3: boolean;
}

function readPrivateText(path: string, maxBytes: number): string {
  const fd = openSync(path, constants.O_RDONLY | constants.O_NOFOLLOW | constants.O_NONBLOCK);
  try {
    const stat = fstatSync(fd);
    if (!stat.isFile() || stat.uid !== process.getuid?.() || (stat.mode & 0o777) !== 0o600 || stat.size > maxBytes) {
      throw new Error("Invalid private file");
    }
    const buffer = Buffer.alloc(maxBytes + 1);
    const length = readSync(fd, buffer);
    if (length > maxBytes || length !== stat.size) throw new Error("Invalid private file size");
    return buffer.toString("utf8", 0, length);
  } finally {
    closeSync(fd);
  }
}

export function readSecret(dir: string): Buffer {
  const value = readPrivateText(secretPath(dir), 65).trim();
  if (!HEX_SECRET.test(value)) throw new Error("Invalid hook secret");
  return Buffer.from(value, "hex");
}

export function ensureSecret(dir: string): Buffer {
  try {
    return readSecret(dir);
  } catch (error) {
    if (record(error).code === "ENOENT") {
      try {
        writePrivateFile(secretPath(dir), randomBytes(32).toString("hex") + "\n", false);
        return readSecret(dir);
      } catch (race) {
        if (record(race).code === "EEXIST") return readSecret(dir);
      }
    }
    throw new CliError("Could not load the private standalone hook secret");
  }
}

export function signEvent(secret: Buffer, body: string | Buffer): Buffer {
  return createHmac("sha256", secret).update(body).digest();
}

export function readEndpoint(dir: string): Endpoint {
  const { port, dedupT3 } = record(JSON.parse(readPrivateText(endpointPath(dir), 128)));
  if (!Number.isInteger(port) || typeof port !== "number" || port < 1 || port > 65535 || typeof dedupT3 !== "boolean") {
    throw new Error("Invalid hook endpoint");
  }
  return { port, dedupT3 };
}
