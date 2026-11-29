import { readFile } from "node:fs/promises";
import { homedir } from "node:os";
import { join } from "node:path";
import WebSocket from "ws";
import { array, integer, record, string } from "../../core/protocol.js";

const SHELL = "1";
const CONFIG = "2";

export class T3ConnectionError extends Error {}

export async function resolveT3Url(override?: string): Promise<URL> {
  let base = override;
  if (!base) {
    const runtime = record(JSON.parse(await readFile(join(homedir(), ".t3/userdata/server-runtime.json"), "utf8")));
    const port = integer(runtime.port);
    if (!port || port > 65535) throw new T3ConnectionError("T3 runtime file has no valid port");
    const host = string(runtime.host, "127.0.0.1");
    const local = host === "0.0.0.0" ? "127.0.0.1" : host === "::" || host === "[::]" ? "::1" : host;
    base = `http://${local.includes(":") && !local.startsWith("[") ? `[${local}]` : local}:${port}`;
  }
  return parseT3Url(base);
}

export function parseT3Url(base: string): URL {
  let url: URL;
  try {
    url = new URL(base);
  } catch {
    throw new T3ConnectionError("Invalid T3 URL");
  }
  if (url.protocol === "ws:") url.protocol = "http:";
  if (url.protocol === "wss:") url.protocol = "https:";
  if (!["http:", "https:"].includes(url.protocol) || url.username || url.password || url.search || url.hash) {
    throw new T3ConnectionError("T3 URL must be an HTTP or WebSocket URL without credentials, query or fragment");
  }
  return url;
}

async function getObject(base: URL, path: string, signal: AbortSignal, token?: string, method = token === undefined ? "GET" : "POST") {
  const operation = path === "/api/auth/session" ? "scope check" : token === undefined ? "descriptor" : "ticket request";
  let response: Response;
  try {
    response = await fetch(new URL(path, base), {
      method,
      headers: token === undefined ? undefined : {
        authorization: `Bearer ${token}`,
        "x-t3-orchestration-protocol": "2",
      },
      redirect: "error",
      signal: AbortSignal.any([signal, AbortSignal.timeout(5000)]),
    });
  } catch {
    throw new T3ConnectionError(`T3 ${operation} endpoint is unreachable`);
  }
  if (!response.ok) {
    await response.body?.cancel();
    throw new T3ConnectionError(`T3 ${operation} returned HTTP ${response.status}`);
  }
  try {
    return record(await response.json());
  } catch {
    throw new T3ConnectionError(`T3 ${operation} returned invalid JSON`);
  }
}

export async function describeT3(base: URL, signal: AbortSignal): Promise<string> {
  const descriptor = await getObject(base, "/.well-known/t3/environment", signal);
  if (descriptor.orchestrationProtocolVersion !== 2 || !string(descriptor.environmentId)) {
    throw new T3ConnectionError("T3 did not advertise orchestration protocol 2");
  }
  return string(descriptor.environmentId);
}

export async function ticketUrl(base: URL, token: string, signal: AbortSignal): Promise<URL> {
  const { ticket } = await getObject(base, "/api/auth/websocket-ticket", signal, token);
  if (typeof ticket !== "string" || !ticket) throw new T3ConnectionError("T3 returned no WebSocket ticket");
  const url = new URL("/ws", base);
  url.protocol = url.protocol === "https:" ? "wss:" : "ws:";
  url.searchParams.set("orchestrationProtocol", "2");
  url.searchParams.set("wsTicket", ticket);
  return url;
}

// T3's client and server both use RpcSerialization.layerJson. See
// packages/client-runtime/src/rpc/session.ts and apps/server/src/ws.ts at ca81b7b9.
export function subscribeT3(input: {
  url: URL;
  cursor?: number;
  signal: AbortSignal;
  chunk: (channel: "shell" | "config", values: unknown[]) => void;
  threadIds: () => ReadonlySet<string>;
  threadChunk: (threadId: string, values: unknown[] | null) => void;
  onDetailRefresh?: (refresh: (() => void) | undefined) => void;
}): Promise<void> {
  return new Promise((resolve, reject) => {
    if (input.signal.aborted) {
      resolve();
      return;
    }

    const socket = new WebSocket(input.url, { handshakeTimeout: 5000, maxPayload: 32 * 1024 * 1024 });
    let lastFrame = Date.now();
    let failure = "T3 WebSocket closed";
    const send = (message: object) => {
      if (socket.readyState === WebSocket.OPEN) socket.send(JSON.stringify(message));
    };
    const request = (id: string, tag: string, payload: object) => {
      send({ _tag: "Request", id, tag, headers: [], payload });
    };
    const details = new Map<string, string>();
    const ended = new Set<string>();
    let nextId = 3;
    let shellReady = false;
    const syncDetails = () => {
      if (!shellReady) return;
      const wanted = input.threadIds();
      const watching = new Set<string>();
      for (const [requestId, threadId] of details) {
        if (wanted.has(threadId)) {
          watching.add(threadId);
        } else {
          details.delete(requestId);
          send({ _tag: "Interrupt", requestId, interruptors: [] });
        }
      }
      for (const threadId of wanted) {
        if (watching.has(threadId) || ended.has(threadId)) continue;
        const id = String(nextId++);
        details.set(id, threadId);
        request(id, "orchestration.subscribeThread", { threadId, acceptBoundedSnapshot: true, acceptDeferredWork: true });
      }
    };
    input.onDetailRefresh?.(syncDetails);
    const stop = () => socket.terminate();
    const timer = setInterval(() => {
      if (Date.now() - lastFrame >= 55_000) {
        failure = "T3 WebSocket heartbeat timed out";
        socket.terminate();
      } else {
        send({ _tag: "Ping" });
        ended.clear();
        syncDetails();
      }
    }, 15_000);
    input.signal.addEventListener("abort", stop, { once: true });

    socket.on("open", () => {
      lastFrame = Date.now();
      request(SHELL, "orchestration.subscribeShell", {
        afterSequence: input.cursor,
        requestCompletionMarker: true,
        omitIdleSubagents: true,
        omitOlderSettled: true,
      });
      request(CONFIG, "subscribeServerConfig", {
        workspaceSnapshotsOnDemand: true,
        providerCatalogsOnDemand: true,
      });
    });
    socket.on("message", (data, binary) => {
      try {
        if (binary) throw new Error();
        const message = record(JSON.parse(data.toString()));
        lastFrame = Date.now();
        switch (message._tag) {
          case "Chunk": {
            const id = string(message.requestId);
            const values = array(message.values);
            if (id === SHELL || id === CONFIG) {
              input.chunk(id === SHELL ? "shell" : "config", values);
            } else {
              const threadId = details.get(id);
              if (!threadId) return;
              input.threadChunk(threadId, values);
            }
            send({ _tag: "Ack", requestId: id });
            if (id === SHELL) {
              shellReady ||= values.some((item) => record(item).kind === "synchronized");
              syncDetails();
            }
            break;
          }
          case "Exit": {
            const id = string(message.requestId);
            if (id === SHELL || id === CONFIG) {
              failure = "T3 ended an RPC subscription";
              socket.terminate();
            } else {
              const threadId = details.get(id);
              if (threadId) {
                details.delete(id);
                ended.add(threadId);
                input.threadChunk(threadId, null);
              }
            }
            break;
          }
          case "Defect":
          case "ClientProtocolError":
            failure = "T3 ended an RPC subscription";
            socket.terminate();
            break;
        }
      } catch {
        failure = "T3 WebSocket returned an invalid RPC frame";
        socket.terminate();
      }
    });
    socket.on("error", () => { failure = "T3 WebSocket connection failed"; });
    socket.on("close", (code) => {
      clearInterval(timer);
      input.onDetailRefresh?.(undefined);
      input.signal.removeEventListener("abort", stop);
      if (input.signal.aborted) resolve();
      else reject(new T3ConnectionError(`${failure} (code ${code})`));
    });
  });
}

export async function sessionScopes(base: URL, token: string, signal: AbortSignal): Promise<unknown[]> {
  const session = await getObject(base, "/api/auth/session", signal, token, "GET");
  return session.authenticated === true ? array(session.permissions ?? session.scopes) : [];
}

export interface RespondCommand {
  type: "runtime-request.respond";
  commandId: string;
  threadId: string;
  requestId: string;
  decision?: "accept" | "decline" | "acceptForSession";
  answers?: Record<string, string>;
}

export interface ModelSelection { instanceId: string; model: string; options?: object }
export type RuntimeMode = "approval-required" | "auto-accept-edits" | "auto" | "full-access";

interface MessageCommand {
  type: "message.dispatch";
  commandId: string;
  threadId: string;
  messageId: string;
  text: string;
  attachments: [];
  createdBy: "user";
  creationSource: "mobile";
  dispatchMode: { type: "start_immediately" };
  deliveryIntent: "auto";
}

interface LaunchThread {
  commandId: string;
  creationSource: "mobile";
  threadId: string;
  projectId: string;
  title: string;
  generateTitle: boolean;
  modelSelection: ModelSelection;
  runtimeMode: RuntimeMode;
  interactionMode: "default";
  workspaceStrategy: { type: "root" };
  initialMessage: { messageId: string; text: string; attachments: [] };
}

export type OperateRequest =
  | { tag: "orchestration.dispatchCommand"; payload: RespondCommand | MessageCommand }
  | { tag: "orchestration.launchThread"; payload: LaunchThread };

export async function dispatchResponse(url: URL, command: RespondCommand, signal: AbortSignal, canSend: () => Promise<boolean>): Promise<boolean> {
  return operateRpc(url, signal, async () =>
    await canSend() ? { tag: "orchestration.dispatchCommand", payload: command } : undefined);
}

export async function operateRpc(
  url: URL, signal: AbortSignal, prepare: () => Promise<OperateRequest | undefined>, timeout = 5000,
): Promise<boolean> {
  signal.throwIfAborted();
  return new Promise((resolve, reject) => {
    const socket = new WebSocket(url, { handshakeTimeout: 5000, maxPayload: 1024 * 1024 });
    let settled = false;
    let sent: OperateRequest | undefined;
    const timer = setTimeout(() => finish(new T3ConnectionError("T3 dispatch timed out")), timeout);
    const stop = () => finish(new T3ConnectionError("T3 dispatch cancelled"));
    const finish = (result: Error | boolean) => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      signal.removeEventListener("abort", stop);
      socket.terminate();
      if (result instanceof Error) reject(result);
      else resolve(result);
    };
    signal.addEventListener("abort", stop, { once: true });
    socket.on("error", () => finish(new T3ConnectionError("T3 dispatch connection failed")));
    socket.once("close", () => finish(new T3ConnectionError("T3 dispatch connection closed")));
    socket.once("open", () => {
      void prepare().then((request) => {
        if (settled) return;
        if (!request || socket.readyState !== WebSocket.OPEN) {
          finish(false);
          return;
        }
        sent = request;
        socket.send(JSON.stringify({ _tag: "Request", id: "1", headers: [], ...request }));
      }).catch(() => finish(new T3ConnectionError("T3 dispatch eligibility check failed")));
    });
    socket.on("message", (data, binary) => {
      try {
        if (binary) throw new Error();
        const frame = record(JSON.parse(data.toString()));
        if (frame._tag === "Exit" && frame.requestId === "1") {
          const exit = record(frame.exit);
          const value = record(exit.value);
          const accepted = sent?.tag === "orchestration.launchThread"
            ? value.threadId === sent.payload.threadId
            : sent && integer(value.sequence) !== undefined;
          if (exit._tag === "Success" && accepted) {
            finish(true);
            return;
          }
          throw new Error();
        }
        if (frame._tag === "Defect" || frame._tag === "ClientProtocolError") throw new Error();
      } catch {
        finish(new T3ConnectionError("T3 rejected the response"));
      }
    });
  });
}
