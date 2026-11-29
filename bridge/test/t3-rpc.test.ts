import { createServer } from "node:http";
import { once } from "node:events";
import { WebSocketServer } from "ws";
import { expect, it, vi } from "vitest";
import { T3Adapter } from "../src/adapters/t3/index.js";
import { record } from "../src/core/protocol.js";
import { StateStore } from "../src/core/state.js";

it("exchanges the bearer for a ticket, acknowledges chunks, and resumes through a project-only snapshot", async () => {
  const seenHeaders: unknown[] = [];
  let tickets = 0;
  const http = createServer((request, response) => {
    if (request.url === "/.well-known/t3/environment" && request.method === "GET") {
      response.end(JSON.stringify({ environmentId: "synthetic", orchestrationProtocolVersion: 2 }));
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
  const thread = {
    id: "thread-one", projectId: "project-one", title: "Update the scoreboard",
    modelSelection: { instanceId: "codex-main", model: "gpt-5" }, status: "running",
    latestRunId: "run-a", updatedAt: "2025-01-01T00:00:00Z",
  };
  const provider = (usedPercent: number) => ({
    instanceId: "codex-main", driver: "codex",
    usageLimits: { checkedAt: "2025-01-01T00:00:00Z", windows: [{ kind: "session", label: "5h", usedPercent }] },
  });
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
          shell("queued", 11), { kind: "synchronized" },
        ]);
      } else if (message.tag === "subscribeServerConfig") send(message.id, [
        { type: "snapshot", config: { providers: [provider(15)], settings: { discarded: true } } },
        { type: "providerStatuses", payload: { providers: [provider(42)] } },
      ]);
    });
  });

  http.listen(0, "127.0.0.1");
  await once(http, "listening");
  const bound = http.address();
  if (!bound || typeof bound === "string") throw new Error("missing test port");
  const state = new StateStore();
  const controller = new AbortController();
  const adapter = new T3Adapter({
    id: "local", name: "Local", url: `http://127.0.0.1:${bound.port}`,
    token: async () => "synthetic-bearer",
  });
  const running = adapter.run((event) => state.apply(adapter.id, event), controller.signal);
  try {
    await vi.waitFor(() => {
      expect(state.current.tasks[0]).toMatchObject({ phase: "running", project: "Stadium", provider: "codex" });
      expect(state.current.quotas[0]?.windows[0]?.used).toBe(42);
      expect(acks).toEqual([[1, "1"], [1, "2"]]);
    });
    for (const client of wss.clients) client.terminate();
    await vi.waitFor(() => {
      expect(state.current.envs[0]?.online).toBe(false);
      expect(state.current.quotas[0]?.status).toBe("stale");
    });
    await vi.waitFor(() => {
      expect(state.current.tasks[0]).toMatchObject({ phase: "queued", project: "Arena" });
      expect(state.current.envs[0]?.online).toBe(true);
      expect(acks).toEqual([[1, "1"], [1, "2"], [2, "1"], [2, "2"]]);
    }, { timeout: 3000 });
    expect(seenHeaders).toEqual(Array.from({ length: 2 }, () => ["Bearer synthetic-bearer", "2"]));
    expect(upgrades).toEqual([1, 2].map((n) => `/ws?orchestrationProtocol=2&wsTicket=test-ticket-${n}`));
    expect(requests[0]).toEqual({
      _tag: "Request", id: "1", tag: "orchestration.subscribeShell", headers: [],
      payload: { requestCompletionMarker: true, omitIdleSubagents: true, omitOlderSettled: true },
    });
    expect(requests[2]).toMatchObject({ tag: "orchestration.subscribeShell", payload: { afterSequence: 10 } });
    expect(requests[1]).toMatchObject({ tag: "subscribeServerConfig", headers: [] });
  } finally {
    controller.abort();
    await running;
    await new Promise<void>((resolve) => wss.close(() => resolve()));
    await new Promise<void>((resolve) => http.close(() => resolve()));
  }
});
