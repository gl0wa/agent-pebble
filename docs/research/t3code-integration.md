# T3 Code integration research

Status: research note, 2026-11. Goal: work out how AgentPebble, a read-mostly companion device, gets live T3 Code state: threads, agents and subagents, approvals and questions, provider quotas, and notifications.

**Source pinned to** `pingdotgg/t3code` tag `v0.1.12`, commit `ca81b7b97a1c4b91e5ac25768d0f6629f37732fd`. This matches the T3 Code (Beta) 0.1.12 desktop app. The server bundled in that app (`app.asar/apps/server/dist/bin.mjs`) reports `serverVersion` 0.1.12, orchestration protocol 2 and DB migration 117. The bundle holds no newer server build. `main` (`cf1f69c`, 0.1.13) changes the relevant contracts only by small additions.

Link prefix: `https://github.com/pingdotgg/t3code/blob/ca81b7b97a1c4b91e5ac25768d0f6629f37732fd/`. All paths below are relative to the repo root.

**TL;DR.** Run a small **bridge daemon** next to each T3 environment (Mac or devbox). It authenticates to the T3 server with an **`orchestration:read`-only bearer session**. That scope exists and is documented, and the server enforces it on every RPC call. The bridge subscribes to two streams over the existing Effect-RPC WebSocket (`/ws`):

- `orchestration.subscribeShell` for threads, status, pending requests and subagents.
- `subscribeServerConfig` for provider usage limits.

It derives attention and phase with the same logic T3 uses for its mobile Live Activities (`packages/shared/src/agentAwareness.ts`). It then serves a compact, versioned device protocol to the ESP32.

Rejected or secondary options:

- **SQLite tailing, logs, hooks:** not viable.
- **MCP + MCP Events (`/mcp`):** the most officially supported route for outside clients, but it carries no quota data and has no LAN push. Keep it as a fallback and as the route for future answer-from-device features.

---

## 1. Architecture of the T3 Code server

**Process model**
- The desktop Electron main process spawns the server as `ELECTRON_RUN_AS_NODE` running `apps/server/dist/bin.mjs --bootstrap-fd 3`.
- The bootstrap payload is `DesktopBackendBootstrap` (`packages/contracts/src/desktopBootstrap.ts`). It carries `desktopBootstrapToken` and is read via `T3CODE_BOOTSTRAP_FD`.
- The server is Effect 4.1.5 throughout (Context services and Layers). Entry points: `apps/server/src/bin.ts` → `server.ts`.
- State lives in `$T3CODE_HOME/userdata/`, whose default parent is `~/.t3`:
  - `statev2.sqlite`, the single SQLite DB (WAL).
  - `secrets/`, holding signing keys.
  - `settings.json` (server settings).
  - `client-settings.json`.
  - `desktop-settings.json`, which includes `serverExposureMode: "local-only" | "network-accessible"` (`DesktopServerExposureMode`, `packages/contracts/src/ipc.ts`) and `tailscaleServeEnabled`.
  - `connection-catalog.json`, the desktop's saved remote environments. It is an encrypted blob (`{version, encryptedCatalog}`), written by `apps/desktop/src/app/DesktopConnectionCatalogStore.ts`, with the client model in `packages/client-runtime/src/connection/catalog.ts`.
  - `relay-clients/<pid>.json`, a ledger of `cloudflared` tunnel processes for T3 Connect so a crashed server can reap them. It is `{version, client:{pid,startTime,command}, owner:{pid,startTime}}`, from `apps/server/src/cloud/RelayClientLedger.ts` and `ManagedEndpointRuntime.ts`. It does not concern us.

**`server-runtime.json`**
- Schema: `PersistedServerRuntimeState` in `apps/server/src/serverRuntimeState.ts`.
- Fields: `version`(1), `pid`, `ownerId?`, `host?`, `privateNetworkOnly?`, `port`, `origin`, `devUrl?`, `startedAt`, `serviceManaged?`, `serverVersion?`, `managedPolicy?`. It contains no secrets.
- `readLiveServerRuntimeState` validates that `pid` is alive. Use it for discovery: port is the default `DEFAULT_PORT = 3773` (`apps/server/src/config.ts`).
- Bind host (`apps/server/src/cli/config.ts` ~L438): `127.0.0.1` in desktop mode, `0.0.0.0` when network exposure is on. `T3CODE_PORT`/`T3CODE_HOST` and the CLI flags override it.

**HTTP surface**
- Defined in `EnvironmentHttpApi`, `packages/contracts/src/environmentHttp.ts`.
- `GET /.well-known/t3/environment` (no auth) returns the descriptor `{environmentId, label, platform, serverVersion, orchestrationProtocolVersion, databaseMigration, capabilities{…~90 feature flags}}`. Use it for version and capability gating.
- `GET /api/auth/session` (no auth needed) returns `{authenticated, auth:{policy, bootstrapMethods, sessionMethods, sessionCookieName, …}}`.
- `GET /api/orchestration/shell[?omitIdleSubagents=1&omitOlderSettled=1&resumeFrom=N]` returns `OrchestrationV2ShellHttpSnapshot`. It needs the `x-t3-orchestration-protocol: 2` header and `orchestration:read`. Handlers are in `apps/server/src/orchestration-v2/http.ts`.
- Also `/api/orchestration/threads/:threadId[/transcript|/bounded|/history]`.
- `POST /mcp` is the MCP Streamable HTTP endpoint (section 5).

**WebSocket RPC**
- Route: `GET /ws` (`apps/server/src/ws.ts` ~L3818).
- Protocol: Effect RPC (`RpcServer.makeProtocolWithHttpEffectWebsocket`, `RpcServer.make(ServerWsRpcGroup)`) with `RpcSerialization.layerJson`, i.e. JSON text frames.
- The query must carry `orchestrationProtocol=2` (`ORCHESTRATION_PROTOCOL_QUERY_PARAM`/`_VERSION`, `packages/contracts/src/environment.ts`). Without it the server replies 426 `orchestration_protocol_incompatible`.
- Optional query params:
  - `frameParts=1` makes the server split frames over 48 KiB into `\u001e`-prefixed parts (`packages/shared/src/socketFrameParts.ts`).
  - `clientSurface`, `clientAppVersion`, `clientDeviceType`, `clientOs`, `connectionMethod`.
- Heartbeat: the server writes `{"_tag":"Pong"}` every 20 s (`apps/server/src/socketHeartbeat.ts`).
- Wire messages:
  - Client → server: `{"_tag":"Request","id":"<n>","tag":"<method>","payload":{…},"headers":[]}`, plus `Ack {requestId}`, which must follow every stream `Chunk` for backpressure, `Interrupt`, `Ping` and `Eof`.
  - Server → client: `Chunk {requestId, values[]}`, `Exit {requestId, exit}`, `Defect`, `Pong`, `ClientProtocolError`.
- Method catalogue:
  - `WS_METHODS` in `packages/contracts/src/rpc.ts` (~L489).
  - `ORCHESTRATION_V2_WS_METHODS` in `packages/contracts/src/orchestrationV2.ts` (~L4100). Its schemas are `OrchestrationV2RpcSchemas` (~L4769); the `Rpc.make` definitions are `WsOrchestrationV2*Rpc` in `rpc.ts`.
- Revoking a session closes its live socket (`sessions.awaitInvalidation`).

**Package status:** `@t3tools/contracts`, `@t3tools/shared` and `@t3tools/client-runtime` are all `private: true`. They are not on npm, so a third party must vendor or reimplement the decoders.

## 2. Auth model (all paths under `apps/server/src/auth/`)

**Policy**
- `resolveServerAuthPolicy` (`EnvironmentAuthPolicy.ts`) selects one of `desktop-managed-local | loopback-browser | remote-reachable`.
- `unsafe-no-auth` exists in the schema but is never selected. Auth is always on.

**Credential resolution**
- `selectRequestCredential` / `authenticateRequest` (`EnvironmentAuth.ts`) try, in order:
  1. The session cookie (`resolveSessionCookieName`; desktop mode uses `<name>_<port>`).
  2. `Authorization: Bearer <token>`.
  3. `Authorization: DPoP <token>` with a `DPoP` proof header.
- A cookie is rejected when the browser `Origin` does not match. Non-browser clients send no `Origin`.

**WebSocket upgrade**
- `authenticateWebSocketUpgrade(request, "rpc")` accepts either `?wsTicket=<ticket>` (plus `&dpop=` when the session is key-bound) or the header credential.
- `POST /api/auth/websocket-ticket[/:use]` with a bearer returns `AuthWebSocketTicketResult {ticket, expiresAt}`. Tickets last 5 min.
- MCP-audience sessions are refused on `/ws`.

**Tokens**
- Format: `base64url(JSON claims).signature`, HMAC-signed with `secrets/server-signing-key` (`SessionStore.ts`).
- Sessions persist in `auth_sessions`. The default TTL is 30 days (`DEFAULT_SESSION_TTL`).
- Principals (`subject`): `desktop-bootstrap`, `one-time-token`, `cloud-connect`, `mcp-client`, and peer links.

**Scopes and enforcement**
- Scopes are `AuthEnvironmentScope` (`packages/contracts/src/auth.ts`): `orchestration:read`, `orchestration:operate`, `settings:write`, `providers:manage`, `environment:maintain`, `preview:operate`, `diagnostics:read`, `terminal:read|operate`, `source-control:write`, `filesystem:read|write`, `access:read|write`, `relay:read|write|configure`.
- Server-side enforcement:
  - `RPC_REQUIRED_SCOPES` in `RpcAuthorization.ts` is exhaustive over `WsRpcMethod`.
  - `requiredScopesForRpcCall` adds payload-dependent rules.
  - Both are installed per socket as the `RpcScopeAuthorization` middleware: `RpcAuthorization.layer(session.scopes)` in `ws.ts`.
- `packages/contracts/src/clientRpcPermissions.ts` is only a client-side pre-check.

**Ways to obtain a scoped token**

All four are official and documented in `docs/user/remote-access.md` ("To choose a token's permissions…") and `docs/internals/04_environment-auth.md`.

1. **CLI, on the host.** `t3 auth session issue --scope orchestration:read --label <name> --ttl <d> --token-only` (`apps/server/src/cli/auth.ts`, `sessionIssueCommand`).
   - It writes straight to the shared DB, so it works while the app runs. The desktop app installs the CLI shim at `~/.t3/bin/t3`.
   - Manage tokens with `t3 auth session list|revoke`.
2. **Pairing code / QR.**
   - Create one with `t3 auth pairing create --scope orchestration:read` or `t3 pair --scope …`, or with Settings → Sharing & access.
   - The code is a one-time 12-char code over `PAIRING_CODE_ALPHABET`, valid 5 min.
   - Exchange it headlessly at `POST /oauth/token` (form-encoded):
     - `grant_type=urn:ietf:params:oauth:grant-type:token-exchange`
     - `subject_token=<code>`
     - `subject_token_type=urn:t3:params:oauth:token-type:environment-bootstrap`
     - `requested_token_type=urn:ietf:params:oauth:token-type:access_token`
     - `scope=orchestration:read`
     - `client_label`, `client_device_type`
   - The response is `AuthAccessTokenResult {access_token, token_type, expires_in, scope}`. The requested scopes can only narrow the grant (`apps/server/src/auth/http.ts` ~L380–460).
   - With a `DPoP` proof the token becomes key-bound and renewable: re-exchange with `subject_token_type=…:access_token`.
3. **`POST /api/auth/pairing-token`.** Lets a client holding `access:write` mint a delegated pairing credential, never with more scopes than it holds itself.
4. **T3 Connect device approval.** A cloud relay flow: a DPoP device key plus an `XXXX-XXXX` verification code (`t3 auth connect-device approve`). It is cloud-only.

**What `orchestration:read` permits**

It covers every method a dashboard needs:
- `orchestration.subscribeShell`, `subscribeThread`, `getThreadFamily`, `getThreadProjection`.
- `subscribeServerConfig`, which carries provider usage limits.
- `subscribeServerLifecycle`.
- `workflows.subscribe` / `workflows.counts`.

It denies `orchestration.dispatchCommand` (`orchestration:operate`), settings, terminals and filesystem access.

Caveat: it also permits reading **all transcript content**: turn items, diffs, command output, search. No narrower "status only" scope exists.

**Other auth surfaces (not useful as the primary path)**
- Guest shares (`/api/guest/*`, one thread, 24 h cookie).
- Peer links (`/api/links/thread/*` SSE, only for another T3 environment).
- MCP OAuth (`/oauth/mcp/*`, tokens valid only on `/mcp`).
- `packages/tailscale`, a wrapper around `tailscale serve`.
- `apps/server/src/device` and `contracts/device.ts` concern iOS/Android simulators, not companion devices.

## 3. Event model

All definitions are in `packages/contracts/src/orchestrationV2.ts` unless noted.

**Shell stream: the right granularity for a device**

`orchestration.subscribeShell` payload `OrchestrationV2SubscribeShellInput`:
- `afterSequence?`
- `httpSnapshotFallback?`
- `knownProjectIdentities?`
- `requestCompletionMarker?`
- `omitIdleSubagents?`
- `omitOlderSettled?`

Items (`OrchestrationV2ShellStreamItem`, ~L2590), keyed by `kind`:
- `snapshot {snapshot: {schemaVersion, snapshotSequence, projects, threads, archivedThreads, olderSettled?}}`
- `synchronized`
- `snapshot-required`
- `project.updated {sequence, project}`
- `project.removed {sequence, projectId}`
- `thread.updated {sequence, location:"active"|"archive", thread: OrchestrationV2ThreadShell}`
- `thread.removed {sequence, location, threadId}`

Each update carries the **whole thread row**, so a consumer only needs a keyed map. The server filters transcript-level events out of the shell (`apps/server/src/orchestration-v2/ShellStream.ts`, `shouldPublishShellApplicationEvent`).

**Resume**
- There is one global sequence (`orchestration_events.sequence`). Resume with `afterSequence = snapshotSequence`.
- Resume is refused, and a new snapshot sent, when any of these holds (`canResumeShellFrom`, `ShellStream.ts` ~L54):
  - the gap exceeds 1000 events;
  - the replay exceeds 8 MB;
  - the requested sequence is below `prunedThroughSequence`.
- Events are retained for 1 day (`RETAINED_EVENT_HISTORY`, `ProjectionMaintenance.ts`).

**`OrchestrationV2ThreadShell` (~L2410): fields relevant to a device**

| Field | Meaning |
|---|---|
| `id`, `projectId`, `title`, `providerInstanceId`, `modelSelection`, `branch` | Identity and context. |
| `status` | `OrchestrationV2ShellThreadStatus`: `idle` plus the run statuses `preparing, queued, starting, running, waiting, completed, interrupted, failed, cancelled, rolled_back`. |
| `activityRunStatus` | `preparing, starting, running, waiting`, or null. |
| `activeRunId`, `latestRunId`, `latestRunStartedAt`, `latestRunCompletedAt` | Run tracking; completion time feeds the "recently completed" view. |
| `lastError`, `lastErrorClass` | Error class includes `usage_limit`. |
| `usageLimitResetAt`, `limitRecovery` | Usage-limit stall and recovery. |
| `pendingRuntimeRequest {id, kind, createdAt, blocking?, userOnly?}` | Approvals and questions. `kind` is a `ProviderRequestKind` (`command, file-read, file-change, mcp-elicitation, permission`, from `providerPolicy.ts`) or `dynamic_tool_call, user_input, auth_refresh`. |
| `pendingBackgroundTasks[]` | kind `subagent, command, monitor, background_task`. |
| `lineage {parentThreadId, relationshipToParent:"fork"\|"subagent", rootThreadId, …}` | Subagent tree. |
| `delegatedFrom {environmentId, threadId, title}` | Cross-environment delegation. |
| `workflowRun` | Workflow origin. |
| `goal` | `ProviderGoalStatus`: `active, paused, blocked, usage_limited, budget_limited, complete`. |
| `settledAt`, `snoozedUntil`, `lastVisitedAt`, `archivedAt` | Inbox state. |
| `latestVisibleMessage` | A summary of the latest message. |

**Thread stream (detail, on demand)**
- `orchestration.subscribeThread {threadId, afterSequence?, …}` produces `snapshot {projection}`, `event {sequence, event: OrchestrationV2DomainEvent}`, `synchronized` or `unknown-event`. The `unknown-event` variant gives forward compatibility.
- Projection `OrchestrationV2ThreadProjection` = `{thread, runs, attempts, nodes, subagents, providerSessions, providerThreads, providerTurns, runtimeRequests, messages, plans, turnItems, checkpoints, …}`.
- Domain event types (`OrchestrationV2DomainEvent`, ~L2189):
  - `thread.*`
  - `run.created|updated`, `run-attempt.*`, `node.updated`
  - `subagent.updated`
  - `provider-session.*`, `provider-turn.updated`
  - `runtime-request.updated`
  - `message.updated`, `turn-item.updated`, `plan.updated`
  - `checkpoint.*`, `context-*`
- `OrchestrationV2Subagent` = `{id, parentNodeId, origin:"provider_native"|"app_owned", childThreadId, status, progress?, workflow?, result}`. This is where **subagent progress** lives. The shell lacks it, so fetch it with `subscribeThread` or `getThreadFamily`.
- `getThreadFamily {threadId}` returns `{snapshotSequence, threads: ThreadShell[]}` for the whole subagent tree.
- Side effect: `subscribeThread` registers the subscriber as a viewer (`ThreadViewers.view`), which bumps that thread's commit priority but records no visit. Use it sparingly.

**Attention, phase and notifications (reusable logic)**
- `packages/shared/src/agentAwareness.ts`:
  - `projectThreadAwarenessV2({environmentId, project, thread, pendingSubagentRequest?})` returns `AgentAwarenessState {phase, headline, detail?, threadTitle, projectTitle, modelTitle, updatedAt, deepLink}`.
  - `AgentAwarenessPhase` = `starting | running | waiting_for_approval | waiting_for_input | completed | failed | stale`.
  - It is a pure function of the ThreadShell.
  - The server already uses it for T3 Connect mobile Live Activities and APNs (`apps/server/src/relay/AgentAwarenessRelay.ts`, which emits `RelayAgentActivityState`). That relay is cloud-only, not local.
- Web desktop notifications (`apps/web/src/components/ThreadNotificationCoordinator.tsx`, `startThreadNotifications`):
  - Attention states: `input | request | approval | failed | limited`.
  - Completion: `ready` with latest run `completed`. The dedup key is `${runId}:${status}` or `${status}:${requestId}`.
  - Threads shown under a parent and snoozed threads are skipped.
- Sidebar status: `resolveSidebarThreadStatus` (`apps/web/src/components/Sidebar.logic.ts`) yields `approval | input | request | preparing | working | waiting | failed | limited | ready`.
- Unseen flags: `hasUnseenCompletion` (same file) and `hasUnseenRunFailure` (`packages/client-runtime/src/state/threadSettled.ts`).
- Milestones (`packages/contracts/src/milestones.ts`, `apps/server/src/milestones/MilestoneHub.ts`):
  - Types: `thread.run_settled` (outcome `completed|failed|interrupted|cancelled`), `thread.needs_input` (`user_input|approval`), `thread.input_resolved`, `thread.guest_request*`, `pr.watch_wake`, `workflow.*`.
  - In memory only, last 1000. Exposed only to MCP outside clients as MCP Events.

**Answering requests (future device features)**
- Use `orchestration.dispatchCommand` with `{type:"runtime-request.respond", commandId, threadId, requestId, decision?, answers?, feedback?}`.
  - `ProviderApprovalDecision` = `accept | acceptForSession | acceptAlways | decline | cancel`.
  - Requires `orchestration:operate`, which also allows sending messages and starting or stopping threads.
- Use `thread.user-input.dismiss` to dismiss a question.
- The MCP tool `t3_pending_request {action: list|read|respond}` answers **questions only, not approvals**.

## 4. Provider usage and quotas

**Contract** (`packages/contracts/src/providerUsageLimits.ts`)
- `ServerProviderUsageLimits {checkedAt, windows[], zeroSpendCap?, resetCredits?, externalUsage?, unavailable?{reason:"unsupported"|"probeFailed"}}`.
- `ServerProviderUsageWindow {id, kind:"session"|"weekly"|"monthly"|"other", label, usedPercent 0–100, resetsAt?, windowDurationMins?, modelIds?, providerIds?}`.
- `ProviderUsageLimitsUpdate {windows}` is a sparse update merged by window id.

**Sources**
- Claude (`apps/server/src/provider/claudeUsageLimits.ts`):
  - SDK probe `usage_EXPERIMENTAL_…` gives `five_hour`, `seven_day`, model-scoped windows and `monthly_spend`.
  - Live updates come from CLI `rate_limit_event` messages (`claudeRateLimitEventToUpdate`).
  - Reset credits come from `api/oauth/usage` (`claudeResetCredits.ts`).
- Codex (`codexUsageLimits.ts`):
  - app-server `account/rateLimits/read`, plus `account/rateLimits/updated` notifications.
  - `primary` maps to the 5 h window and `secondary` to weekly.
- Other drivers: Antigravity (Google quota API), Muse (`packages/provider-muse/src/server/usageLimits.ts`), and external hubs (`apps/server/src/usage/UsageLimitSources.ts`, cliproxy or generic HTTP `HttpQuotaResponse`).
- Refresh: a full probe every `providerHealthRefreshInterval`, default 5 min (`DEFAULT_PROVIDER_HEALTH_REFRESH_INTERVAL`). Live provider events push in between.
- Quotas are not persisted in the DB. The per-instance cache `caches/<instanceId>.json` is not rehydrated.

**Exposure to clients**
- `subscribeServerConfig` (scope `orchestration:read`) streams `ServerConfigStreamEvent`, tagged by `type`:
  - `snapshot {config}`, where `config.providers[]` is `ServerProvider {instanceId, driver, displayName?, enabled, installed, status, auth, usageLimits?}`.
  - `providerStatuses`.
  - `providerStatusDeltas`, sent if the client opts in with `providerStatusDeltas:true`.
  - `usageLimitSourcesUpdated`, sent with `usageLimitSources:true`.
  - `settingsUpdated` and others.
- `server.refreshProviders` forces a probe.
- Per-thread stalls: `ThreadShell.usageLimitResetAt` and `lastErrorClass="usage_limit"`.
- `usage.ts` / `server.getUsageSummary` give token and cost history, not quotas. That may suit a "today's spend" view.

Note that the `snapshot` event also includes server settings. The bridge should keep only `providers[].{instanceId, driver, displayName, status, usageLimits}`.

## 5. MCP surface

- Endpoint: `POST /mcp` (`MCP_HTTP_PATH`, `apps/server/src/mcp/McpHttpServer.ts`), Streamable HTTP. Requests carrying a browser `Origin` are refused.
- Agents inside T3 get a per-thread session token (`McpSessionRegistry`).
- Outside clients use OAuth: `/.well-known/oauth-authorization-server`, `/oauth/mcp/register|authorize|token|revoke`, implemented in `McpOAuth.ts`.
  - Access levels are `AuthMcpClientAccess` = `read-only | approval-required | auto-accept-edits | auto | full-access`. One-time approval codes look like `READ-XXXXXXXXXXXX`.
  - User doc: `docs/user/outside-agents.md`.
- Read-only tools include `t3_thread_list`, `t3_thread_read`, `t3_thread_search`, `t3_thread_wait`, `t3_project_list`, `t3_project_read`, `orchestrator_capabilities`, `t3_environment_read`, `list_scheduled_tasks` and `t3_worktree_list`.
  - Write tools are refused for read-only clients (`McpToolAccess.refuseReadOnlyClient`).
  - Agent-only tools (`delegate_task`, `task_status`, `create_threads`, `device_*`, `preview_*`, …) are hidden from or refused for outside clients.
- **MCP Events** (`io.modelcontextprotocol/events`, `McpHttpServer.layerMilestoneEvents`, `McpWebhookTransport.ts`):
  - Milestones can be polled, streamed or delivered by webhook.
  - Webhooks must target public `https` unless the host is listed in `T3CODE_MCP_WEBHOOK_ALLOWED_HOSTS`.
  - A subscription lasts at most 1 h before renewal.
- Gaps: there are no usage limits over MCP, and responses are LLM-oriented text and JSON.

## 6. Integration options compared

| Option | Data coverage | Officially supported? | Stability | Security | Effort |
|---|---|---|---|---|---|
| **A. `/ws` Effect RPC with an `orchestration:read` bearer (recommended)** | Full: shell, subagent families, pending requests, quotas, live push with resume. | Scoped tokens, CLI and pairing are documented. The wire protocol is internal: private packages, but versioned (`orchestrationProtocol=2`, capability flags, `unknown-event`, additive optional fields). | Medium. The contract moves weekly, mostly additively. Pin the version and gate on the descriptor `capabilities`. | Server-enforced scope, revocable. Downside: the scope can read all transcripts, so the token stays on the bridge, never on the device. | Moderate. Implement Request/Chunk/Ack, decode the needed subset, and resume. |
| B. HTTP `GET /api/orchestration/shell` polling | Shell only, no push (supports `resumeFrom`). | Same as A. | Same as A. | Same as A. | Low. A good first milestone and fallback. |
| C. MCP outside client, read-only plus MCP Events | Threads, projects, milestone notifications. No quotas, no fine-grained progress. | Yes: the intended outside-client API. | Higher: tools are a product surface. | OAuth consent, true read-only level, 1 h subscriptions. | Moderate. Needs an OAuth client and MCP Events. Webhooks to LAN need an env var. |
| D. Tail `statev2.sqlite` | Everything, raw. | No. | Low: migration 117, in-place `json_set`, per-release migrations, 1-day event pruning, WAL. | Needs read access to the file that also holds `auth_sessions`. | High, and brittle. |
| E. Logs (`userdata/logs`) | Partial. | No. | Low. | Logs may contain content. | High. |
| F. Hooks or plugins | n/a | No plugin system. `/api/hooks/:hookId/:token` is **inbound** (it triggers scheduled tasks). Claude Code hooks would bypass T3 state and miss Codex and other providers. | n/a | n/a | n/a |
| G. T3 Connect agent-activity relay | Phase, headline, per thread. | Product feature, but cloud and APNs only. | n/a | Leaves the LAN. | Not accessible. |

SQLite schema notes (read-only inspection, schema only):
- Event store: `orchestration_events(sequence PK AUTOINCREMENT, event_id, aggregate_kind, stream_id, stream_version, event_type, occurred_at, command_id, causation_event_id, correlation_id, actor_kind, payload_json, metadata_json, application_event_version)`.
- Projections: `orchestration_v2_projection_{threads,runs,run_attempts,nodes,subagents,runtime_requests,messages,turn_items,provider_*,checkpoints,…,metadata}`, each holding `payload_json`.
- Also `workflow_*`, `scheduled_tasks`, `auth_sessions`, `auth_pairing_links`, `auth_connect_devices`, `peer_environment_links`, and legacy v1 `projection_*` tables.
- Migrations live in `apps/server/src/persistence/Migrations/`.

## 7. Local verification (this machine, read-only)

Done against the running 0.1.12 server, with port and host taken from `server-runtime.json`:

| Request | Result |
|---|---|
| `GET /.well-known/t3/environment` | 200: protocol 2, migration 117, capability flags present. |
| `GET /api/auth/session` | 200, `authenticated:false`. Methods: `desktop-bootstrap, one-time-token` / `browser-session-cookie, bearer-access-token, dpop-access-token`. |
| `GET /api/orchestration/shell` without credentials | 401 `auth_invalid`. |
| `GET /ws` without protocol | 426 `orchestration_protocol_incompatible`. |
| WS upgrade with protocol and no credential | Rejected. |

**Not done:** an authenticated subscribe. Minting a token (`t3 auth session issue`) writes an `auth_sessions` row, which is a T3 state change, so it was left to the user. A probe script was prepared that does: bearer → `POST /api/auth/websocket-ticket` → `ws://127.0.0.1:<port>/ws?orchestrationProtocol=2&wsTicket=…`, sends `subscribeShell` and `subscribeServerConfig`, acks chunks, and prints only aggregates.

Minimal wire example:

```jsonc
// → client
{"_tag":"Request","id":"1","tag":"orchestration.subscribeShell","headers":[],
 "payload":{"omitIdleSubagents":true,"omitOlderSettled":true}}
// ← server (repeat; reply with {"_tag":"Ack","requestId":"1"} after each Chunk)
{"_tag":"Chunk","requestId":"1","values":[{"kind":"snapshot","snapshot":{"snapshotSequence":123,"projects":[…],"threads":[…]}}]}
{"_tag":"Chunk","requestId":"1","values":[{"kind":"thread.updated","sequence":124,"location":"active","thread":{…}}]}
```

## 8. Recommended architecture

```
 T3 server (Mac)  ─┐  /ws Effect-RPC JSON, orchestration:read bearer (30d, revocable)
 T3 server (devbox)┼──► agent-pebble-bridge (Node/TS, on the Mac or the devbox, launchd/systemd)
 future orchestrators ┘        │  normalise → compact device model, dedupe notifications,
                               │  multiplex N environments, hold all T3 credentials
                               ▼
                 ESP32-S3  ◄── WS (LAN; small JSON or CBOR frames), mDNS _agentpebble._tcp
```

**Why a bridge, not ESP32 → T3 directly**

- **Reachability.** The desktop server binds `127.0.0.1` by default. Device reachability would force network exposure of a full-power server.
- **Blast radius.** The only adequate scope (`orchestration:read`) exposes all transcripts and diffs. A token on a stealable device is worse than a token on the Mac. Device ↔ bridge auth can be its own narrow, revocable credential.
- **MCU limits.** A shell snapshot is the full `ThreadShell` rows of every active thread, easily 100s of KB; frames can exceed 48 KiB. The RPC needs Ack backpressure and resume logic, and payloads carry unknown fields from weekly schema churn. TLS on the ESP32-S3 (mbedTLS) is feasible with PSRAM but costs about 40–50 KB RAM per session. Keeping the device on one long-lived LAN socket to the bridge is simpler.
- **Multiple sources.** The Mac and devbox environments, and later other orchestrators (Claude Code standalone, Codex CLI, CI), all map into one device model. The bridge is the adapter layer, and the device firmware stays orchestrator-agnostic.
- **Logic reuse.** The bridge can vendor `agentAwareness.ts`/`Sidebar.logic.ts` semantics, or port them, in TS. Doing that in C++ on device is costlier.

**Bridge internals (T3 adapter)**

1. Discovery: read `server-runtime.json` (local) or a configured URL (devbox over the tailnet). Probe `/.well-known/t3/environment`, then check `orchestrationProtocolVersion == 2` and the needed `capabilities`.
2. Token: `t3 auth session issue --scope orchestration:read --label agent-pebble-bridge --ttl 30d --token-only`. On a remote host, exchange a pairing code instead (`/oauth/token` with `scope=orchestration:read` and a DPoP key for renewal). Store it in the OS keychain.
3. Get a ticket from `/api/auth/websocket-ticket`, then open `/ws?orchestrationProtocol=2&frameParts=1&clientSurface=…`.
4. Subscribe:
   - `orchestration.subscribeShell {omitIdleSubagents:true, omitOlderSettled:true, httpSnapshotFallback:true}`. Keep a `Map<threadId, ThreadShell>` and `lastSequence`. On reconnect, resume with `afterSequence`.
   - `subscribeServerConfig {providerStatusDeltas:true, workspaceSnapshotsOnDemand:true, providerCatalogsOnDemand:true, usageLimitSources:true}`. Keep only provider usage.
   - Optionally `workflows.counts`.
5. When a thread has live subagents or `pendingBackgroundTasks`, call `getThreadFamily`. Use `subscribeThread` only for the thread focused on the device, to get subagent `progress`. Then unsubscribe (`Interrupt`).
6. Derive the phase with the logic of `projectThreadAwarenessV2`. Derive notifications from phase transitions, using T3's keys (`runId:status`, `status:requestId`). Skip snoozed threads and subagent children, matching T3's own notifier.
7. Later answering (approvals/questions) needs a second, separately approved `orchestration:operate` token, and `dispatchCommand runtime-request.respond`. Gate it behind physical confirmation on the device.

**Device protocol sketch (bridge → device, v1)**

```ts
type Hello  = { t:"hello", v:1, bridge:string, envs: Env[] }
type Env    = { id:string, name:string, kind:"t3"|"claude-cli"|"codex-cli"|string, online:boolean }
type Task   = { id:string, env:string, project:string, title:string,      // titles truncated (~48 chars)
                parent?:string,                                           // subagent/delegated child → tree
                phase:"queued"|"starting"|"running"|"waiting_approval"|"waiting_input"
                     |"limited"|"completed"|"failed"|"interrupted"|"idle",
                agent:{ provider:string, model:string },                  // "claude"/"codex"/...
                startedAt?:number, endedAt?:number,                       // epoch s
                progress?:{ done?:number, total?:number, label?:string }, // from subagent.progress / goal
                request?:{ id:string, kind:"approval"|"question"|"auth", summary:string, blocking:boolean },
                children?:number, limitResetAt?:number, seq:number }
type Quota  = { provider:string, account?:string, windows:
                { kind:"session"|"weekly"|"monthly"|"other", label:string, used:number /*0-100*/, resetsAt?:number }[],
                status:"ok"|"unavailable", checkedAt:number }
type Notice = { t:"notify", id:string, task:string, level:"info"|"attention"|"error",
                kind:"completed"|"failed"|"needs_approval"|"needs_input"|"limited", text:string, at:number }

// frames: {t:"state", tasks:Task[] /*active + last N completed*/, quotas:Quota[], seq}
//         {t:"task", task:Task}  {t:"task.del", id}  {t:"quota", quota:Quota}  Notice
// device → bridge: {t:"ack", id} (notice seen) | {t:"focus", task} (opt-in detail/progress)
//                  | later {t:"respond", request, decision|answers, confirm:<nonce>}
```

Size budget: cap `state` to about 8 KB (for example 12 active plus 8 recent tasks) so the device can parse it with ArduinoJson into PSRAM. Use deltas afterwards.

**Device auth to the bridge.** Pair with a short code shown on the round screen. The bridge stores a per-device key, and frames carry an HMAC, or the bridge serves TLS with a pinned self-signed cert. All T3 credentials stay on the bridge.

## 9. Upstream proposals for T3 Code

1. **A narrow scope, e.g. `activity:read`.** It would allow the shell stream, `getThreadFamily`, `workflows.counts`, and provider usage limits, but not transcripts, turn items, diffs, command output or search, and not server settings. Today `orchestration:read` is the minimum, and it exposes all content.
2. **A local awareness stream.** Expose what `AgentAwarenessRelay` already computes for T3 Connect Live Activities (`RelayAgentActivityState` / `AgentAwarenessState`) locally, as an RPC `subscribeAgentAwareness` or an SSE endpoint (`eventStreamResponse.ts` already exists). Include quota windows. This directly serves companion devices, menu-bar widgets and watch apps.
3. **Usage limits for outside clients.** Add a read-only MCP tool or event for usage limits, and let the LAN or loopback webhook allowlist be set in settings rather than only through `T3CODE_MCP_WEBHOOK_ALLOWED_HOSTS`.
4. **A `requests:respond` scope.** It would answer `runtime-request.respond` and `thread.user-input.dismiss` only, without the rest of `orchestration:operate`. This is a safe "approve from device" scope.
5. **Published contracts.** Publish `@t3tools/contracts` (or generated JSON Schema for the WS and stream items), and document the Effect RPC framing as a supported third-party protocol.
6. **Headless device pairing for local environments.** Make the T3 Connect `connect-device` verification-code UX available for local environments too: a device shows a code, the user approves in Settings.
