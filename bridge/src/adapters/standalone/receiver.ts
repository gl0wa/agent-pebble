import { timingSafeEqual } from "node:crypto";
import { createServer } from "node:http";
import type { IncomingMessage, Server, ServerResponse } from "node:http";
import { parseEvent } from "./events.js";
import type { HookEvent } from "./events.js";
import { HEX_SECRET, HOOK_PATH, LOOPBACK, MAX_EVENT_BYTES, SIGNATURE_HEADER, signEvent } from "./transport.js";

const MAX_CLOCK_SKEW_MS = 30_000;
const BURST = 120;
const REQUESTS_PER_MS = 40 / 1000;

function limiter(clock: () => number): () => boolean {
  let tokens = BURST;
  let last = clock();
  return () => {
    const now = clock();
    tokens = Math.min(BURST, tokens + (now - last) * REQUESTS_PER_MS);
    last = now;
    if (tokens < 1) return false;
    tokens--;
    return true;
  };
}

function respond(res: ServerResponse, status: number): void {
  res.writeHead(status, { connection: "close" }).end();
}

function receive(req: IncomingMessage, res: ServerResponse, secret: Buffer,
  consume: (event: HookEvent) => void, allow: () => boolean): void {
  if (req.method !== "POST" || req.url !== HOOK_PATH) return respond(res, 404);
  const signature = req.headers[SIGNATURE_HEADER];
  if (typeof signature !== "string" || !HEX_SECRET.test(signature)) return respond(res, 401);
  if (req.headers["content-type"] !== "application/json") return respond(res, 415);
  if (Number(req.headers["content-length"]) > MAX_EVENT_BYTES) return respond(res, 413);

  const chunks: Buffer[] = [];
  let length = 0;
  const timeout = setTimeout(() => req.destroy(), 1000);
  res.once("close", () => clearTimeout(timeout));
  req.on("error", () => res.destroy());
  req.on("data", (chunk: Buffer) => {
    length += chunk.length;
    if (length <= MAX_EVENT_BYTES) chunks.push(chunk);
    else {
      req.pause();
      respond(res, 413);
    }
  });
  req.on("end", () => {
    if (res.writableEnded) return;
    const body = Buffer.concat(chunks, length);
    if (!timingSafeEqual(signEvent(secret, body), Buffer.from(signature, "hex"))) return respond(res, 401);
    if (!allow()) return respond(res, 429);
    let event: HookEvent | undefined;
    try {
      event = parseEvent(JSON.parse(new TextDecoder("utf-8", { fatal: true }).decode(body)));
    } catch {
      return respond(res, 400);
    }
    if (!event || Math.abs(Date.now() - event.at) > MAX_CLOCK_SKEW_MS) return respond(res, 400);
    consume(event);
    respond(res, 204);
  });
}

export async function startReceiver(port: number, secret: Buffer, consume: (event: HookEvent) => void,
  clock = () => performance.now()): Promise<{ server: Server; port: number }> {
  const allow = limiter(clock);
  const server = createServer({ maxHeaderSize: 2048, headersTimeout: 1000, requestTimeout: 1500,
    connectionsCheckingInterval: 500 }, (req, res) => receive(req, res, secret, consume, allow));
  server.maxConnections = 32;
  server.setTimeout(1000, (socket) => socket.destroy());
  return new Promise((resolve, reject) => {
    server.once("error", reject);
    server.listen(port, LOOPBACK, () => {
      server.off("error", reject);
      const address = server.address();
      if (!address || typeof address === "string") {
        server.close();
        reject(new Error("No hook listener address"));
      } else resolve({ server, port: address.port });
    });
  });
}
