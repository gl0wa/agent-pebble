# Proposed T3 Code changes for companion devices

**Status: draft, not filed.** These proposals come from building the AgentPebble bridge against
T3 Code v0.1.12 (`ca81b7b`). Background: [t3code-integration research](../research/t3code-integration.md) §9.
Each item could become one upstream issue.

## 1. A narrow `activity:read` scope

**Problem.** `orchestration:read` is the smallest scope that gives a client thread status. It also exposes every
transcript, diff, command output and search result. A companion device, menu-bar widget or watch only needs
the information an inbox shows.

**Proposal.** Add an `activity:read` scope. It would allow `orchestration.subscribeShell`, `getThreadFamily`,
`workflows.counts`, the subagent status and progress events (`subagent.updated`, without `result`), and provider
`usageLimits`. It would deny everything else: turn items, messages, diffs, terminal output, search and settings.
Enforcement fits the existing method-to-scope table in `apps/server/src/auth/RpcAuthorization.ts`.

**Impact.** A stolen bridge token would then reveal titles and status, not code or conversations.

## 2. A local agent-awareness stream

**Problem.** T3 already computes `AgentAwarenessState` (`packages/shared/src/agentAwareness.ts`), the phase,
headline and deep link per thread, for T3 Connect Live Activities (`apps/server/src/relay/AgentAwarenessRelay.ts`).
But it publishes this only to the cloud relay. Local clients have to re-implement the phase logic, and AgentPebble
ports it from `agentAwareness.ts` and `Sidebar.logic.ts`.

**Proposal.** Expose `subscribeAgentAwareness` as an RPC, or as an SSE endpoint (`eventStreamResponse.ts` already
exists). It would emit `{threadId, phase, headline, projectTitle, modelTitle, updatedAt, pendingRequest?}`, plus
the provider usage windows, and it would be gated by `activity:read`.

## 3. Usage limits for external clients

**Problem.** Quota windows reach WebSocket clients only inside `subscribeServerConfig`, mixed in with server settings.
MCP outside clients get none. Also, webhooks to loopback or LAN hosts need the `T3CODE_MCP_WEBHOOK_ALLOWED_HOSTS` environment variable.

**Proposal.** Add a read-only MCP tool or event for provider usage limits. Allow the webhook host allowlist to be
configured in Settings.

## 4. A `requests:respond` scope

**Problem.** Approving a command from a device needs `orchestration:operate`, which can also send messages, start
and stop threads, and more.

**Proposal.** Add a scope that allows only `runtime-request.respond` and `thread.user-input.dismiss` through
`orchestration.dispatchCommand`. AgentPebble already keeps the operate credential separate and requires
hold-to-confirm on the device, but a narrower scope would make "approve from your desk" safe by default.

## 5. Published contracts

**Problem.** `@t3tools/contracts` is private, and the Effect RPC framing (Request, Chunk, Ack) is undocumented for
third parties. Integrations pin against source at a specific commit.

**Proposal.** Publish the contracts package, or generated JSON Schema for the WebSocket messages and stream items.
Document the RPC framing and the protocol versioning policy (`orchestrationProtocol`).

## 6. Code-based pairing for headless local devices

**Problem.** A headless client gets a token either by running the CLI on the host or through the pairing-code
token exchange, and both are awkward for devices.

**Proposal.** Reuse the T3 Connect `connect-device` verification-code flow for local environments. The device or
bridge shows a code, and the user approves it, with a chosen scope, in **Settings → Sharing & access**.
