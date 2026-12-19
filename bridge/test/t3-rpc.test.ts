import { createServer } from "node:http";
import { once } from "node:events";
import { WebSocketServer } from "ws";
import { expect, it, vi } from "vitest";
import { T3Adapter } from "../src/adapters/t3/index.js";
import { authHeaders, pairT3 } from "../src/adapters/t3/auth.js";
import { parseT3Url } from "../src/adapters/t3/rpc.js";
import { record } from "../src/core/protocol.js";
import { StateStore } from "../src/core/state.js";

it("resumes the shell and follows subagent details only while their thread is active", async () => {
  const seenHeaders: unknown[] = [];
  let tickets = 0;
  const http = createServer((request, response) => {
    if (request.url === "/.well-known/t3/environment" && request.method === "GET") {
      response.end(JSON.stringify({ environmentId: "synthetic", orchestrationProtocolVersion: 2 }));
    } else if (request.url === "/api/auth/session" && request.method === "GET") {
      response.end(JSON.stringify({ authenticated: true, scopes: ["orchestration:read"] }));
    } else if (request.url === "/api/auth/websocket-ticket" && request.method === "POST") {
      seenHeaders.push([request.headers.authorization, request.headers["x-t3-orchestration-protocol"]]);
      response.end(JSON.stringify({ ticket: `test-ticket-${++tickets}` }));
    } else {
      response.writeHead(404).end();
    }
  });
  const wss = new WebSocketServer({ server: http });
  const requests: Record<string, unknown>[] = [];
  const upgrades: string[] = [];
  const acks: [number, unknown][] = [];
  const interrupts: unknown[] = [];
  let settleThread: (() => void) | undefined;
  const thread = {
    id: "thread-one", projectId: "project-one", title: "Update the scoreboard",
    modelSelection: { instanceId: "codex-main", model: "gpt-5" }, status: "running",
    latestRunId: "run-a", updatedAt: "2025-01-01T00:00:00Z",
  };
  const provider = (usedPercent: number) => ({
    instanceId: "codex-main", driver: "codex",
    usageLimits: { checkedAt: "2025-01-01T00:00:00Z", windows: [{ kind: "session", label: "5h", usedPercent }] },
  });
  const native = {
    id: "native-node", origin: "provider_native", driver: "claude", title: "Arrange the cones",
    status: "running", prompt: "Discarded instructions",
  };
  const delegated = {
    id: "delegate-node", origin: "app_owned", childThreadId: "delegated", driver: "codex",
    title: "Count the cones", status: "running", result: "Discarded response",
  };
  wss.on("connection", (socket, request) => {
    upgrades.push(request.url ?? "");
    const connection = upgrades.length;
    const shell = (status: string, sequence: number) => ({
      kind: "thread.updated", location: "active", sequence, thread: { ...thread, status },
    });
    const send = (requestId: unknown, values: unknown[]) =>
      socket.send(JSON.stringify({ _tag: "Chunk", requestId, values }));
    socket.on("message", (data) => {
      const message = record(JSON.parse(data.toString()));
      if (message._tag === "Ack") {
        acks.push([connection, message.requestId]);
        return;
      }
      if (message._tag === "Interrupt") {
        interrupts.push(message.requestId);
        send(message.requestId, [{ kind: "event", event: { type: "subagent.updated", payload: native } }]);
        socket.send(JSON.stringify({ _tag: "Exit", requestId: message.requestId, exit: { _tag: "Success" } }));
        return;
      }
      if (message._tag !== "Request") return;
      requests.push(message);
      if (message.tag === "orchestration.subscribeShell") {
        if (connection === 1) send(message.id, [
          { kind: "snapshot", snapshot: { snapshotSequence: 10, threads: [thread],
            projects: [{ id: "project-one", title: "Stadium" }], archivedThreads: [] } },
          { kind: "synchronized" },
        ]);
        else send(message.id, [
          { kind: "snapshot", resolvedRepositoryIdentityRoots: ["synthetic"],
            snapshot: { snapshotSequence: 50, threads: [], archivedThreads: [],
              projects: [{ id: "project-one", title: "Arena" }] } },
          shell("queued", 12), { kind: "synchronized" },
        ]);
      } else if (message.tag === "subscribeServerConfig") send(message.id, [
        { type: "snapshot", config: { providers: [provider(15)], settings: { discarded: true } } },
        { type: "providerStatuses", payload: { providers: [provider(42)] } },
      ]);
      else if (message.tag === "orchestration.subscribeThread") {
        send(message.id, [
          { kind: "snapshot", projection: { subagents: [native], turnItems: [{ id: "item-demo", type: "assistant", text: "Scoreboard tests passed." }], messages: [{ text: "Discarded message" }] } },
          { kind: "event", event: { type: "subagent.updated", payload: { ...native, progress: "Setting up" } } },
          { kind: "event", event: { type: "subagent.updated", payload: delegated } },
        ]);
        settleThread = () => {
          const ended = new Date().toISOString();
          send(message.id, [{ kind: "event", event: { type: "subagent.updated", payload: {
            ...native, status: "completed", completedAt: ended, updatedAt: ended,
          } } }]);
          send("1", [shell("queued", 11)]);
        };
      }
    });
  });

  http.listen(0, "127.0.0.1");
  await once(http, "listening");
  const bound = http.address();
  if (!bound || typeof bound === "string") throw new Error("missing test port");
  let clock = Math.floor(Date.now() / 1000);
  const state = new StateStore(() => clock);
  const controller = new AbortController();
  const adapter = new T3Adapter({
    id: "local", name: "Local", url: `http://127.0.0.1:${bound.port}`,
    token: async () => "synthetic-bearer",
  });
  const running = adapter.run((event) => state.apply(adapter.id, event), controller.signal);
  try {
    await vi.waitFor(() => {
      expect(state.current.tasks[0]).toMatchObject({ phase: "running", project: "Stadium", provider: "codex" });
      expect(state.current.tasks[0]?.children).toBe(2);
      expect(state.current.tasks.slice(1)).toEqual(expect.arrayContaining([
        expect.objectContaining({ phase: "running", title: native.title, progress: { label: "Setting up" } }),
        expect.objectContaining({ phase: "running", title: delegated.title }),
      ]));
      expect(state.current.quotas[0]?.windows[0]?.used).toBe(42);
      expect(acks).toEqual([[1, "1"], [1, "2"], [1, "3"]]);
    });
    const entry = adapter.contextCatalog().find(entry => entry.title === thread.title);
    expect(entry).toMatchObject({ env: "local", project: "Stadium" });
    const contextSession = new AbortController();
    expect(await adapter.voiceContext(entry!.id, contextSession.signal)).toContain("Scoreboard tests passed.");
    contextSession.abort();
    settleThread?.();
    await vi.waitFor(() => {
      expect(interrupts).toEqual(["3"]);
      expect(state.current.envs[0]?.online).toBe(true);
      expect(state.current.tasks.map(({ phase }) => phase)).toEqual(["queued", "completed"]);
    });
    clock = Math.floor(Date.now() / 1000) + 61;
    state.refresh();
    expect(state.current.tasks.map(({ phase }) => phase)).toEqual(["queued"]);
    for (const client of wss.clients) client.terminate();
    await vi.waitFor(() => {
      expect(state.current.envs[0]?.online).toBe(false);
      expect(state.current.quotas[0]?.status).toBe("stale");
      expect(adapter.contextCatalog()).toEqual([]);
    });
    await vi.waitFor(() => {
      expect(state.current.tasks[0]).toMatchObject({ phase: "queued", project: "Arena" });
      expect(state.current.envs[0]?.online).toBe(true);
      expect(acks).toEqual([[1, "1"], [1, "2"], [1, "3"], [1, "3"], [1, "1"], [2, "1"], [2, "2"]]);
    }, { timeout: 3000 });
    expect(seenHeaders).toEqual(Array.from({ length: 2 }, () => ["Bearer synthetic-bearer", "2"]));
    expect(upgrades).toEqual([1, 2].map((n) => `/ws?orchestrationProtocol=2&wsTicket=test-ticket-${n}`));
    expect(requests[0]).toEqual({
      _tag: "Request", id: "1", tag: "orchestration.subscribeShell", headers: [],
      payload: { requestCompletionMarker: true, omitIdleSubagents: true, omitOlderSettled: true },
    });
    expect(requests.filter(({ tag }) => tag === "orchestration.subscribeThread")).toMatchObject([{
      payload: { threadId: "thread-one", acceptBoundedSnapshot: true },
    }]);
    expect(requests[3]).toMatchObject({ tag: "orchestration.subscribeShell", payload: { afterSequence: 11 } });
    expect(requests[1]).toMatchObject({ tag: "subscribeServerConfig", headers: [] });
  } finally {
    controller.abort();
    await running;
    await new Promise<void>((resolve) => wss.close(() => resolve()));
    await new Promise<void>((resolve) => http.close(() => resolve()));
  }
});

it("requires HTTPS for non-loopback T3 origins and before creating any credential header", async () => {
  const fetch = vi.spyOn(globalThis, "fetch");
  try {
    for (const url of ["http://t3.example.test", "ws://192.0.2.4", "http://localhost.example.test"]) {
      expect(() => parseT3Url(url)).toThrow("require HTTPS");
    }
    expect(() => authHeaders(new URL("http://192.0.2.4"), "POST", "sample-bearer")).toThrow("require HTTPS");
    await expect(pairT3(new URL("http://192.0.2.4"), "orchestration:read", "sample-code")).rejects.toThrow("require HTTPS");
    expect(fetch).not.toHaveBeenCalled();
    expect(parseT3Url("wss://t3.example.test").protocol).toBe("https:");
    for (const base of ["http://localhost", "http://127.1.2.3", "http://[::1]"]) {
      expect(authHeaders(parseT3Url(base), "POST", "sample-bearer")).toEqual({ authorization: "Bearer sample-bearer" });
    }
  } finally {
    fetch.mockRestore();
  }
});
