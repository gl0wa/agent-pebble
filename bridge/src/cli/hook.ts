import { museEvent, museRecords } from "../adapters/standalone/muse.js";
import { request } from "node:http";
import { homedir } from "node:os";
import { isAbsolute } from "node:path";
import { configDir } from "../config.js";
import { isProvider, isT3Hook, normaliseHook } from "../adapters/standalone/events.js";
import { HOOK_PATH, LOOPBACK, readEndpoint, readSecret, SIGNATURE_HEADER, signEvent } from "../adapters/standalone/transport.js";

const MAX_INPUT_BYTES = 4 * 1024 * 1024;

async function readInput(): Promise<unknown> {
  const chunks: Buffer[] = [];
  let length = 0;
  const timeout = setTimeout(() => process.stdin.destroy(), 750);
  try {
    for await (const chunk of process.stdin) {
      length += chunk.length;
      if (length <= MAX_INPUT_BYTES) chunks.push(chunk);
      else chunks.length = 0;
    }
    if (length > MAX_INPUT_BYTES) return;
    return JSON.parse(Buffer.concat(chunks, length).toString("utf8"));
  } finally {
    clearTimeout(timeout);
  }
}

function post(port: number, body: string, signature: Buffer): Promise<void> {
  return new Promise((resolve) => {
    const req = request({ hostname: LOOPBACK, port, path: HOOK_PATH, method: "POST", agent: false,
      signal: AbortSignal.timeout(150), headers: {
        "content-type": "application/json", "content-length": Buffer.byteLength(body),
        [SIGNATURE_HEADER]: signature.toString("hex"),
      },
    }, (res) => {
      res.destroy();
      resolve();
    });
    req.once("error", () => resolve());
    req.end(body);
  });
}

export async function hookCommand([provider, flag, path, ...extra]: string[]): Promise<void> {
  try {
    if (process.stdin.isTTY || (!isProvider(provider) && provider !== "muse") || extra.length || (flag !== undefined &&
      (flag !== "--config-dir" || !path || !isAbsolute(path)))) return;
    const dir = path ?? configDir();
    if (provider === "muse") {
      const t3 = Boolean(process.env.T3CODE_THREAD_ID?.trim());
      for await (const item of museRecords(process.stdin)) {
        const event = museEvent(item, process.cwd(), homedir(), t3);
        if (!event) continue;
        try {
          const endpoint = readEndpoint(dir);
          if (t3 && endpoint.dedupT3) continue;
          const body = JSON.stringify(event);
          await post(endpoint.port, body, signEvent(readSecret(dir), body));
        } catch { /* The bridge may restart during a run. */ }
      }
      return;
    }
    const endpoint = readEndpoint(dir);
    if (endpoint.dedupT3 && isT3Hook(provider, process.env)) return;

    const event = normaliseHook(provider, await readInput(), performance.timeOrigin, homedir(), process.env);
    if (!event) return;
    const body = JSON.stringify(event);
    await post(endpoint.port, body, signEvent(readSecret(dir), body));
  } catch {
    // Observation is best-effort. Hook output would be visible to the provider.
  } finally {
    if (!process.stdin.readableEnded && !process.stdin.destroyed && !process.stdin.isTTY) {
      process.stdin.on("error", () => {});
      process.stdin.resume();
      setTimeout(() => process.stdin.destroy(), 750).unref();
    }
  }
}
