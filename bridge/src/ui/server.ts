import { randomBytes, timingSafeEqual } from "node:crypto";
import { readFile } from "node:fs/promises";
import { createServer } from "node:http";
import type { IncomingMessage, ServerResponse } from "node:http";
import type { AddressInfo } from "node:net";
import { CliError } from "../config.js";
import { DEVICE_PORT } from "../core/protocol.js";

export const UI_PORT = 8790;
export const SESSION_TTL_MS = 12 * 60 * 60 * 1000;

const STATIC = new Map([
  ["/", ["index.html", "text/html; charset=utf-8"]],
  ["/app.js", ["app.js", "text/javascript; charset=utf-8"]],
  ["/style.css", ["style.css", "text/css; charset=utf-8"]],
] as const);

export class UIError extends Error {
  constructor(readonly status: number, message: string) { super(message); }
}

export function json(res: ServerResponse, status: number, value: unknown): void {
  res.writeHead(status, { "Content-Type": "application/json; charset=utf-8" }).end(JSON.stringify(value));
}

function matches(actual: string | undefined, expected: string | undefined): boolean {
  return !!actual && !!expected && actual.length === expected.length && /^[a-f0-9]+$/u.test(actual) &&
    timingSafeEqual(Buffer.from(actual, "ascii"), Buffer.from(expected, "ascii"));
}

type Route = (req: IncomingMessage, res: ServerResponse, url: URL, signal: AbortSignal) => Promise<void>;

export async function startUI(options: {
  port: number;
  route?: Route;
  now?: () => number;
  onExchange?: () => void;
}) {
  if (!Number.isInteger(options.port) || options.port < 0 || options.port > 65535 || options.port === DEVICE_PORT) {
    throw new CliError("Use a settings port separate from the device port");
  }
  const now = options.now ?? Date.now;
  let token: string | undefined = randomBytes(16).toString("hex");
  const cookieName = `pebble_ui_${randomBytes(8).toString("hex")}`;
  const stop = new AbortController();
  let session: { id: string; csrf: string; origin: string; expires: number; life: AbortController } | undefined;
  let expiry: NodeJS.Timeout | undefined;
  const assets = new URL("../../dist-ui/", import.meta.url);
  const server = createServer({ requestTimeout: 120_000, maxHeaderSize: 8192 }, (req, res) => {
    res.setHeaders(new Headers({
      "Cache-Control": "no-store",
      "Content-Security-Policy": "default-src 'self'; script-src 'self'; style-src 'self'; connect-src 'self'; object-src 'none'; base-uri 'none'; frame-ancestors 'none'; form-action 'self'",
      "Cross-Origin-Resource-Policy": "same-origin",
      "Referrer-Policy": "no-referrer",
      "X-Content-Type-Options": "nosniff",
      "X-Frame-Options": "DENY",
    }));
    void handle(req, res).catch((error: unknown) => {
      if (res.destroyed) return;
      if (res.headersSent) res.end();
      else if (error instanceof UIError) json(res, error.status, { error: error.message });
      else json(res, 500, { error: "The settings operation failed." });
    });
  });

  async function handle(req: IncomingMessage, res: ServerResponse): Promise<void> {
    const { port } = server.address() as AddressInfo;
    const host = req.headers.host;
    if (req.headersDistinct.host?.length !== 1 || (host !== `127.0.0.1:${port}` && host !== `localhost:${port}`)) {
      throw new UIError(403, "Invalid host.");
    }
    const origin = `http://${host}`;
    if (!req.url?.startsWith("/") || req.url.startsWith("//") || req.url.includes("\\")) {
      throw new UIError(400, "Invalid request target.");
    }
    const url = new URL(req.url, origin);
    const method = req.method;
    if (method !== "GET" && method !== "POST" && method !== "PUT" && method !== "DELETE") {
      throw new UIError(405, "Method unavailable.");
    }
    const write = method !== "GET";
    if (write && req.headers.origin !== origin) throw new UIError(403, "Invalid origin.");
    const csrf = req.headers["x-pebble-csrf"];
    if (url.pathname === "/api/session/exchange" && method === "POST") {
      // The single-use fragment secret is the CSRF proof for the bootstrap request.
      if (typeof csrf !== "string" || !matches(csrf, token)) throw new UIError(403, "Invalid or used launch token.");
      options.onExchange?.();
      token = undefined;
      session = { id: randomBytes(32).toString("hex"), csrf: randomBytes(32).toString("hex"),
        origin, expires: now() + SESSION_TTL_MS, life: new AbortController() };
      expiry = setTimeout(() => session?.life.abort(), SESSION_TTL_MS).unref();
      res.setHeader("Set-Cookie", `${cookieName}=${session.id}; Path=/api; Max-Age=${SESSION_TTL_MS / 1000}; HttpOnly; SameSite=Strict`);
      json(res, 200, { csrf: session.csrf });
      return;
    }

    if (url.pathname.startsWith("/api/")) {
      const current = session;
      const cookie = req.headers.cookie?.split(/;\s*/u).find((part) => part.startsWith(cookieName + "="));
      if (!current || current.origin !== origin || now() >= current.expires ||
          !matches(cookie?.slice(cookieName.length + 1), current.id)) {
        throw new UIError(401, "Open a new session with pebble ui.");
      }
      if (write && (typeof csrf !== "string" || !matches(csrf, current.csrf))) {
        throw new UIError(403, "Invalid CSRF token.");
      }
      if (url.pathname === "/api/session" && method === "GET") {
        json(res, 200, { csrf: current.csrf });
        return;
      }
      if (options.route) {
        const client = new AbortController();
        const onClose = () => client.abort();
        res.once("close", onClose);
        if (res.destroyed) client.abort();
        try {
          await options.route(req, res, url, AbortSignal.any([current.life.signal, stop.signal, client.signal]));
        } finally {
          res.off("close", onClose);
        }
        return;
      }
    } else if (!write) {
      const asset = STATIC.get(url.pathname as "/" | "/app.js" | "/style.css");
      if (asset) {
        const bytes = await readFile(new URL(asset[0], assets)).catch(() => {
          throw new UIError(503, "Build the settings assets with npm run build.");
        });
        res.writeHead(200, { "Content-Type": asset[1] }).end(bytes);
        return;
      }
    }
    throw new UIError(404, "Page unavailable.");
  }

  await new Promise<void>((resolve, reject) => {
    server.once("error", reject);
    server.listen(options.port, "127.0.0.1", () => {
      server.off("error", reject);
      resolve();
    });
  });
  const { port } = server.address() as AddressInfo;
  return {
    url: `http://127.0.0.1:${port}/#token=${token}`,
    async close() {
      clearTimeout(expiry);
      stop.abort();
      await new Promise<void>((resolve) => {
        server.close(() => resolve());
        server.closeAllConnections();
      });
    },
  };
}
