# AgentPebble Companion: a supported Mac product

Status: proposal, not an implemented release. Prepared 2026-12-19 from the
experimental companion at commit `97af80a`. Some source references describe that
branch and may not yet exist on main. No runtime configuration, service, firmware,
or Home Assistant changes are part of this proposal.

[Interactive concept](companion-concept.html) — invented data, no network requests or device control.

## Product recommendation

Ship **AgentPebble for Mac**: a signed, notarized menu-bar application with guided
setup, a small settings window, and a background bridge that keeps the physical
Pebble useful when the window is closed. Keep the TypeScript bridge and LVGL
firmware. Give the companion a supported engine with explicit provider,
retrieval, and action interfaces. Reuse that engine for Linux.

The promise is: **press Speak, ask about your work or home, and get a short,
accurate answer or a clearly identified action.** One entry point, with the
focused task as a hint rather than a restriction. No mandatory AgentPebble account,
no required hosted relay, and no Terminal for the supported Mac install.

The product remains open source. Ship the app, bridge, firmware, protocol,
packaging, updater integration, test harness, and connector contracts in the public
repository. Provider services may cost money; show that before enabling them.
Code licensing does not automatically grant model-weight redistribution rights.

This selects an engineering direction, not a pricing model or proof of market
demand. The existing product-discovery questions remain open.

## Three credible versions

### A. Bridge Plus — the smallest supported product

Package the existing daemon and browser settings UI, add a launcher and dependency
installer, unify voice settings, and implement project lookup and limited HA
control. Users get a working device with fewer manual steps. Linux headless
support follows naturally.

Strength: smallest migration and fastest feedback. Weakness: browser-session
lifecycle, notifications, repair, and background-service ownership still feel like
several tools. A bootstrap script that needs Homebrew is a contributor path, not
"anybody can install it." Choose this if native app distribution cannot be staffed.

### B. Mac Companion — recommended release

A SwiftUI menu-bar shell owns onboarding, login-item consent, notifications,
Keychain access, updates, and repair. A bundled, pinned Node runtime runs the
existing bridge outside the source checkout. A narrow, versioned local IPC API
serves the app; the browser UI remains a supported advanced/headless client.

Strength: a native Mac experience without rewriting working device and adapter
code. Cost: two implementation languages, signed helper packaging, and a real
release-engineering obligation. Prove the helper's installed lifecycle before
building lots of UI. Prefer a small native shell over duplicating domain logic.

Alternative shell: Tauri if a cross-platform desktop window is needed immediately.
It can reuse UI code, but still requires platform-specific service registration,
secrets, native dependency packaging, updates, and accessibility verification.
Electron is viable if Chromium consistency outweighs runtime size and idle cost;
it is not necessary for the current settings surface.

### C. Pebble Hub — the ambitious destination

An always-on Linux host owns the bridge, speech workers, and source connections.
The Mac app is its control surface. Multiple Pebbles and a software push-to-talk
client share scoped capabilities. A small context service prepares fresh briefs,
tracks unresolved blockers, and answers follow-ups across environments.

Strength: home control remains available when the laptop sleeps. Cost: another
machine to operate, remote setup, identity and access management, and more failure
modes. Start with one authoritative hub; automatic multi-host failover would risk
duplicate actions and is explicitly later work. A network relay alone cannot
make a sleeping Mac answer.

Build B with interfaces that permit C. Do not make C a prerequisite for the first
install. A supplies useful early delivery slices of B.

## The experience to build

### First ten minutes

1. Download the appropriate signed Mac build, drag it to Applications, and open it.
   No Node, Python, package manager, coding CLI, or ESP-IDF prerequisite.
2. Choose **Try without a device**, **Set up a Pebble**, or **Use existing setup**.
   The demo uses invented activity and cannot send actions.
3. Detect local T3 and offer explicit connection. Show remote environments as
   separate choices. Explain read access before pairing; request operate access
   only when enabling actions. Do not silently import every linked environment.
4. Adopt an existing enrolled bridge or enroll over USB. Show the exact board and
   preserve keys, grants, Wi-Fi profiles, and firmware. Back up before any flash;
   flashing is a separate, optional flow, not an onboarding default.
5. Choose **Local speech** and a reasoning backend. Show download sizes, progress,
   cancellation, storage requirements, license information, and what leaves the
   computer. Offer status-only use before large downloads finish.
6. Test the microphone, transcript, and speaker. The test must distinguish missing
   dependencies, permission denial, silence, disconnected device, and a failed
   model. Do not request Mac microphone permission when audio comes from Pebble.
7. Optional Home Assistant setup: enter server, authorize access using the supported
   HA flow or a securely entered token, test read access, select exposed entities,
   and set aliases and allowed actions. Never imply OAuth exists until verified.
8. Show **Ready** with the device, T3 sources, speech, and reasoning each independently
   checked. Offer launch-at-login and a short explanation of Mac sleep behavior.

Download and inference speed depend on hardware and network. "Ten minutes" is a
usability objective, not a promise independent of those conditions.

### Every day

The menu-bar popover answers "is it ready?" with a compact device indicator,
source health, and one useful recovery action. The window has **Overview,
Connections, Voice, Permissions, Devices, Diagnostics**. Advanced model and
network settings are subordinate to the working setup.

On Pebble, keep one Speak entry point. After recognition, show the selected target
when it matters. Questions answer immediately; changes follow the policy below.
Follow-ups such as "what about the other project?" keep a bounded conversation
context. Changing the focused card does not silently redirect an already prepared
action. The user can interrupt playback and cancel unsent work.

Examples using invented projects:

- "How is Atlas going?" → retrieve the matching project's current tasks and recent
  relevant activity; "The build passed. Its deployment still needs approval."
- "Why did it fail yesterday?" → search available historical thread context; cite
  a source in the app. If that history is unavailable, say so.
- "Tell it to fix the failing test" → show the environment, thread, and complete
  proposed instruction; hold to send. Acknowledgement says "sent," not "fixed."
- "Turn on the living room light" → resolve a configured alias or ask which group;
  execute only the action the user authorized under the device's HA permissions.
- "And dim it to thirty percent" → reuse the last unambiguous light target within
  the conversation; ask again after expiry or a target-changing clarification.

The Mac app offers keyboard and screen-reader access to setup, health, transcripts,
and action review. Color is never the only status signal. Device text remains
useful with sound disabled or during quiet hours.

## Architecture and ownership

```text
Mac shell / browser settings / CLI
                 │ versioned local control API
                 ▼
Bridge supervisor ─ device connection + existing protocol
  ├─ configuration, secrets references, health, update compatibility
  ├─ companion coordinator: session → retrieve → propose → authorize → execute
  ├─ T3 adapter: project/thread discovery + bounded context + action dispatch
  ├─ Home Assistant adapter: exposed catalog + typed state/service operations
  ├─ speech workers: STT and TTS, bounded queues and cancellation
  └─ reasoning adapter: structured turns, tools, deadlines and usage accounting
```

The daemon owns device connections and runtime state. Closing settings does not
stop it. The shell asks the daemon to change settings; CLI and browser clients use
the same validated commands. Native code owns platform affordances, not a second
implementation of action policy. Keep the existing protected browser interface;
never add an unauthenticated localhost control endpoint for convenience.

Use a per-user background service, without root. On macOS prototype supported
ServiceManagement/login-item packaging and signed helper updates. On Linux use a
systemd user unit and retain a headless CLI. A persistent Linux hub needs explicit
boot/login lifecycle documentation; an ordinary user unit alone is not a guarantee
of starting at boot. Ship architecture-specific native dependencies.

Version app, control API, bridge, settings schema, and device capabilities
explicitly. Negotiate compatibility rather than equating all their version
numbers. Model downloads are managed assets outside the application bundle.

### Companion coordinator

Use an explicit state machine: listening, transcribing, resolving, clarifying,
preparing, awaiting confirmation, executing, speaking, cancelled, failed. Attach
conversation, turn, source, and operation identities separately. A device socket
identity is not a durable conversation or operation identity.

All external calls have deadlines and cancellation. Limit simultaneous reasoning
and speech jobs; foreground requests preempt optional prefetch. Killing a helper
requires an escalation deadline and cleanup. Bound queues, output sizes, model
responses, conversation lifetime, and source retrieval budgets.

Preserve complete bounded recognized text internally. Display truncation must not
truncate action semantics. The experimental session path clips text before the
companion branch; preserve an explicit clipping flag and reject mutation proposals
from clipped input. Ask for a shorter recording instead of guessing the missing
qualifier. Show a complete action review, or require review in the app when it
cannot fit safely on the device.

### T3 project retrieval

Add a read-only capability interface independent of launch permissions:

- `listProjects(environment, cursor)` and `searchProjects(query, environments)`;
- `searchThreads(project, query, cursor)`;
- `readThreadContext(thread, before, maxBytes)`;
- `readCurrentStatus(target)`.

These are proposed bridge interfaces, not claims that current T3 exposes those RPC
names. Verify supported APIs and scope requirements against the installed T3
version. Advertise capability limitations and do not scrape its internal database
as a hidden fallback.

Maintain a small host-side project/thread index keyed by environment and stable
source identity. Refresh from supported events or bounded polls. Resolve exact
names, configured aliases, and fuzzy candidates; ask when multiple credible
matches exist. A task chosen on the screen is a hint, not permission to ignore a
spoken project name. Keep the limited device task projection separate from the
full host-side retrieval catalog.

Fetch only relevant context, with source revision and freshness metadata. No full
transcript dump on every turn, and no speculative claims about repository files
unless a separately authorized source actually supplies them. A short spoken
answer can have a detailed source card in the app.

### Home Assistant control

Use a dedicated adapter. Verify MCP availability, exposed tool schemas and entity
selection during setup. Use HA's supported APIs for typed operations; MCP is a
transport/integration choice, not an authorization boundary. Pin supported
capabilities and translate them into a narrow internal action schema. No arbitrary
URL, shell command, or unrestricted service name supplied by the reasoning model.

Initial scope: selected lights, on/off, absolute brightness, and state questions.
Scenes/scripts may be separately exposed after their effects are reviewed. Keep
locks, alarms, doors, and arbitrary scripts out of the initial automatic policy.
Respect existing HA automations; do not rewrite them to accommodate the companion.
Show the difference between selecting a room area and selecting a light group.

Configured aliases resolve to stable targets. Never hard-code one owner's room
inventory into the public app. Unknown, unavailable, overlapping, and ambiguous
targets need explicit handling. Read back current state where practical: HA
accepting a service call is weaker evidence than observing the requested state,
and even state readback does not prove a physical lamp illuminated.

### Authorization and outcome tracking

Question answering needs source read access. T3 mutations keep a fresh device
hold-to-confirm and a separately enabled operate credential. HA starts in review
mode; onboarding may enable **spoken commands for selected lights** so an explicit
push-to-talk request can execute without a second gesture. That permission is
per device and per capability, revocable, and checked by host code every time.

Treat transcripts, entity labels, tool responses, and retrieved context as data.
The model proposes a typed action; it cannot grant access, alter the allowlist, or
execute directly. Validate target, arguments, source state, grant, and confirmation
at dispatch. Prefer absolute operations (set brightness) over toggles.

Keep a bounded operation journal with `prepared`, `submitted`, `acknowledged`,
`observed`, `failed`, and `unknown` outcomes. Use upstream idempotency identifiers
where available. After a disconnect, reconcile a submitted operation; do not
blindly retry it. "Exactly once" cannot be promised across arbitrary providers.
A lost confirmation expires; reconnecting never resurrects its authority. Persist
only the minimal identifiers and outcome needed for recovery, with private access
and a retention limit. Do not persist full prompts or household state by default.

## Providers and performance

Split speech recognition, reasoning, and synthesis into independent interfaces.
Each exposes readiness, capabilities, cancellation, model identity, and typed
failures. Support the present CLI adapter for existing users, with version checks
and clear authentication recovery. It must not be the only onboarding path.

For the first supported release, ship local STT and local TTS and one well-tested
reasoning API adapter with user-supplied credentials. Confirm the provider's
supported integration, cost model, and distribution terms before choosing it.
Offer a local reasoning endpoint as an advanced option once it passes the same
structured-output and action-policy tests. No automatic provider change, credential
reuse, or cloud fallback without explicit configuration.

The settings screen must distinguish **audio stays local** from **transcripts and
selected task context may be sent to a reasoning provider**. A fully local preset
is only available when all selected components actually run locally. Without
reasoning access, deterministic status and selected explicit HA commands can still
work if their local grammar has been validated; open-ended chat reports unavailable.

Optimize measured bottlenecks in this order:

1. Keep small speech workers warm during active use, then unload on idle. Use
   separate energy-saving and ready-to-talk policies; expose the memory tradeoff.
2. Avoid subprocess startup per turn when a supported SDK/API or persistent worker
   can provide bounded cancellation. Keep process isolation for heavyweight speech.
3. Route deterministic status requests locally and retrieve context concurrently
   with transcription only when a reliable target is already known.
4. Cache briefings by source revision, target, grants, provider, and prompt version.
   Cancel stale prefetch, cap concurrency, and never prefetch mutations.
5. Stream validated sentences to TTS, with bounded buffering and playback cancellation.
   Keep the existing PCM wire format first; measure before introducing a codec.
6. Add local pronunciation aliases and an opt-in transcript correction flow rather
   than retaining every recording for speculative future training.

### Proposed release budgets, not measured results

On a declared baseline Mac with warm models and a stable LAN, target p95:

| Measure | Target | Measurement boundary |
| --- | --- | --- |
| Listening feedback | ≤ 150 ms | Button event to visible/listening cue |
| Local status reply | ≤ 2 s | End of speech to first audible answer |
| General question reply | ≤ 5 s | End of speech to first useful spoken sentence |
| Light acknowledgement | ≤ 3 s | End of speech to observed state or explicit pending result |
| Cancel playback | ≤ 250 ms | Cancel received to silence |
| Reconnect after route returns | ≤ 10 s | Usable route to fresh device state |

Measure cold start separately. Record p50/p95, error rate, CPU, peak RSS, idle power,
download size, and external cost by workload and backend. Cloud latency is an
observed dependency, not an app-controlled guarantee. Require idle CPU below 1%
on the declared baseline with optional prefetch off; establish memory budgets
from the packaging spike before advertising numbers. No invented performance scores.

## Packaging, recovery, and privacy

Distribute a signed/notarized application and stapled disk image from GitHub
Releases. Apple Silicon is the first fully tested target; Intel support needs its
own native dependency build and test matrix before being advertised. Establish
minimum macOS version during the service/speech packaging spike.

Bundle the pinned runtime, bridge, settings assets, speech executable, and native
serial dependencies. Download large weights separately with resumable progress,
size/digest validation and provenance. Inventory licenses for binaries, voices,
models, fonts, and updater dependencies. Publish an SBOM, source tag, dependency
locks, build instructions, and artifact provenance. Document which signing steps
cannot be reproduced by contributors without maintainer credentials.

Use an established Mac updater with a signed feed, stable/preview channels,
visible release notes, and staged adoption. Validate every nested executable's
signing and permissions. Do not update during recording, pending confirmation,
action dispatch, or firmware transfer. An interrupted update must leave a usable
previous version. Code rollback does not automatically reverse config migrations:
use versioned, backed-up migrations with explicit compatibility checks.

Store secrets in Keychain through an abstract secret store; Linux uses Secret
Service where available and a documented private-file option for headless hosts.
Config contains references, not embedded keys. Import existing private files only
with explicit migration intent, preserve a rollback path, and never silently
re-enroll a paired device. Keychain-locked sessions report unavailable rather than
falling back to weaker credential storage.

Record count/timing/error-class diagnostics without audio, transcripts, household
entity names, real project names, credentials, or home paths. Raw debugging capture
is an explicit temporary setting. Support bundles show a preview and require a
user action to export; nothing is uploaded automatically. Uninstall offers to keep
or remove pairing and model data and explains that revoking source credentials
may be a separate operation.

## Using the existing device during development

The current installed bridge remains the sole owner of its enrolled device.
A source branch is not an isolated runtime: the installed service may point into
the checkout. Do not rebuild its output, restart it, overwrite its config, or run
a competing bridge as part of proposal work.

The first connected prototype should be an app shell observing the existing
bridge through its private control socket. It can show readiness and recovery
information without taking over the device or copying its credentials. Test new
companion behavior with invented fixture streams and simulated conversations.

A later opt-in runtime trial needs an explicit **Use preview bridge** switch:
preflight compatibility, back up private configuration, stop the old owner, start
the preview with the same enrolled identity and compatible registry, then require
a fresh state handshake. Never run both owners concurrently. On failure, stop the
preview, restore compatible config, and restart the original. Do not reconnect
stale confirmations or replay pending actions. Preserve firmware unless a named
capability requires an independently reviewed update.

This proposal does not claim that a preview is connected. The existing production
prototype connection is preserved; connecting a different runtime is a separate
step with observable rollback criteria.

## Delivery plan and evidence required

Use focused PRs with independent acceptance gates. Do not turn the entire redesign
into a single unreviewable release.

| Slice | Concrete deliverable | Exit evidence |
| --- | --- | --- |
| 0. Baseline | Recorded fixture scenarios, stage timings, capability inventory | Current limits and reproducible benchmark harness documented |
| 1. Supported engine | Unified versioned config, provider interfaces, clipping fix, operation lifecycle | Cancellation, permission revocation, stale context, and duplicate-dispatch tests |
| 2. Mac shell spike | Installed signed helper + menu-bar health + read-only existing bridge view | Runs without checkout/Homebrew; quit, login, sleep, update and uninstall verified |
| 3. Global T3 conversation | Project/thread discovery, retrieval and clarification | Invented multi-environment corpus; no wrong-target action in the release suite |
| 4. Selected HA control | Setup, aliases, light permissions, typed dispatch | Contract tests, mock service tests, read-only live check; user-run real-light acceptance |
| 5. First-use product | Onboarding, model downloads, voice test, repair, preview takeover | Clean Mac install and interrupted migration/update recovery |
| 6. Mac release candidate | Installer, compatibility matrix, source and binary release procedure | Multi-day soak and human voice/accessibility evaluation |
| 7. Linux | Packaged daemon, browser UI, systemd lifecycle and secret-store choice | Clean install on declared distro/architecture; headless restart and update tests |

A release suite must include identical project names on different servers, unseen
projects, old/unavailable history, provider outage, revoked credentials, short and
clipped speech, malformed structured output, prompt-like text in source data,
permission changes between proposal and dispatch, cancelled speech, disconnected
speakers, mixed home/work requests, ambiguous rooms, HA timeouts after submission,
and restart during every operation phase.

Use fake upstreams to test mutations. Read-only live validation cannot prove a
lamp actually switches or that physical audio sounds good; those are explicitly
manual acceptance items. UI/device protocol changes update the protocol first,
bridge and firmware together, fixtures, and deliberate simulator goldens.

Have new users install without the author watching. Record completion, blocked
steps, time excluding downloads, and recovery success. A credible first gate is
four of five completing setup unaided; this is formative evidence, not a market
claim. Run a seven-day owner pilot with counts of useful answers, missed intent,
wrong-target proposals, and interruptions. Any wrong-target execution blocks the
release. Clean-room installation, signed distribution, and actual device trials
are required before calling the product production-ready.

## Advanced features worth earning

- **Preparation with provenance:** detect a stalled task, fetch permitted context,
  and prepare a brief before the user presses Speak. Show when it was prepared and
  invalidate it on source change. No unattended fixes hidden behind a summary.
- **Cross-project reasoning:** compare related failures across explicitly selected
  projects, retrieve supporting evidence, and offer a next step. Start with lexical
  search; add a local semantic index only after retrieval evaluation demonstrates
  value. Index deletion follows source removal.
- **Conversational action composition:** "Dim the desk light and ask Atlas to rerun
  the tests." Decompose into separately authorized actions; show partial outcomes.
  There is no distributed transaction across HA and T3, and no fictional undo.
- **Multiple surfaces:** the Mac hotkey, physical Pebble, and a future Linux hub
  share the engine but retain distinct device grants and conversation boundaries.
  Software-only use makes evaluation possible before buying hardware.
- **Adaptive local performance:** benchmark available hardware, recommend model
  presets, and show quality/memory/latency tradeoffs using measured results.
- **Quiet proactive help:** user-selected triggers and interruption budgets, with
  daily limits and an easy off switch. Always-listening audio and autonomous
  household actions are not required for this product to feel intelligent.

## Immediate implementation recommendation

Start with engine hardening and a minimal Mac shell observing the existing bridge.
Then deliver all-project T3 retrieval and selected-light HA control behind the
same coordinator. Prove packaging and lifecycle early, before polishing dozens of
screens. Keep the short voice personality and simple device interactions; invest
complexity in reliable retrieval, authorization, recovery, and installation.

### Source evidence

At experimental commit `97af80a`, inspect:

- `bridge/src/voice/companion.ts`: separate config, Claude process per turn,
  bounded conversation memory and contextual prompt construction.
- `bridge/src/voice/session.ts`: transcript limits, confirmation, dispatch and
  playback lifecycle.
- `bridge/src/adapters/t3/index.ts` and `activity.ts`: focused-thread context and
  current project/action discovery limitations.
- `bridge/src/voice/whisper.ts` and `neural.ts`: external speech binary and separate
  on-demand neural worker.
- `bridge/src/cli/service.ts`: installed service currently references runtime and
  checkout paths.
- `bridge/src/ui/server.ts`, `api.ts` and `bridge/ui/`: existing protected local
  settings surface to reuse.
- [Architecture](../architecture.md), [protocol](../protocol.md),
  [release process](../release.md), and [bridge setup](../../bridge/README.md).
