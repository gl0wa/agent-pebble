# Voice companion preview

This bridge-only preview builds on `feat/speak-local`. It is not the native Mac installer or a
production assistant. Existing companion/provider, Whisper, Kokoro, device protocol and firmware
configuration remain compatible. No firmware update is needed for these additions.

## Project context

With the companion enabled, auto voice can ask about a named project or thread on any configured
T3 environment: “How is Workshop on remote?” The bridge matches names from each adapter's shell
catalog, asks for an environment/thread when names collide, and reads up to three threads using the
existing `orchestration.subscribeThread` bounded snapshot. Temporary subscriptions are cancelled
when the lookup finishes. Read-only credentials suffice; the focused task is never reassigned.
An unrelated question or a Home Assistant reply therefore does not redirect the next T3 reply.
Named project/thread lookups are read-only, even if a model proposes a draft. Open the intended
task on the device before giving an unqualified instruction such as “tell it to rerun tests”.
Environment qualifiers accept configured display names as well as environment IDs.

Limits are explicit in the companion context: at most 256 recent catalog entries per environment,
three thread digests, 1500 bytes each, with a two-second lookup budget. This is recent activity,
not full history search. The existing shell subscription omits older settled threads; archived or
omitted threads cannot be discovered by this preview. Name matching is literal and case-insensitive,
not semantic search. Repeat an ambiguous query with the environment and thread title. No selection
is carried across clarification turns. The configured companion model receives these redacted
snippets, just as it previously received focused-thread context; they are not sent raw to the device.

## Selected Home Assistant lights

Create `home-assistant.json` in the private bridge configuration directory, outside the checkout.
The following identifiers are invented examples:

```json
{
  "enabled": true,
  "allowVoiceMutations": false,
  "url": "https://home.example.test",
  "tokenFile": "/private/example-ha-token",
  "lights": [
    { "id": "light.demo_desk", "aliases": ["desk lamp", "desk light"] },
    { "id": "light.demo_wall", "aliases": ["wall light"] }
  ]
}
```

The URL must be an HTTPS origin with a normally trusted certificate, no credentials, path, query
or fragment. The token file must belong to the bridge user, be private (0600), and contain only the
token. The JSON file must also be owned by the bridge user and mode 0600. Invalid/missing config
disables the integration. Configuration is read for each route and dispatch. No token reaches the
model or device, and redirects are rejected. Only configured `light.*` entities are eligible.

Supported English utterances:

- “Check the desk lamp” / “Is the desk lamp on?” reads state and optional brightness.
- “Turn the desk lamp on” / “Switch off the desk lamp” sets an absolute state.
- “Set the desk lamp to 40 percent” sets absolute brightness (0–100).

The deliberately narrow parser produces a typed proposal; the host checks its target, action,
brightness and grants before sending a fixed service request. The model never chooses a URL,
entity or arbitrary service. Duplicate aliases, unknown targets, relative changes and compound
commands require clarification; repeat the entire command with a unique configured alias.
Pronoun-only follow-ups (“turn it off”) are not supported. Home routing runs before focused T3
routing in auto mode, even when the companion model is disabled. Explicit reply/answer/new modes
retain their T3 meaning.

Read state works without a mutation grant. A spoken change executes only if both
`allowVoiceMutations: true` and the authenticated device's live `voice` grant permit it at dispatch.
**That opt-in authorizes immediate execution of the explicit spoken command, without a second hold.**
Leave it false for read-only testing. A Home Assistant mutation is never offered as a T3 action.
Its transcript and result use existing text reply frames with no action buttons. Existing T3
mutations still require their hold-to-confirm offer.

A successful service response says “accepted”, not “verified”. A timeout, cancellation after dispatch,
connection loss or non-success service response leaves the outcome unknown. The bridge never retries
it. Read state before issuing another command. Cancelling cannot undo a request already delivered.
Requests have a four-second deadline, state bodies are capped at 64 KiB, and playback is bounded.
Audit entries record only action/outcome/time, not aliases, entities, tokens or spoken text.

All transcripts over 280 UTF-8 bytes now fail before routing, including companion routing. This
prevents a clipped condition or negation from becoming a mutation. Oversized or invalid structured
companion drafts are rejected rather than clipped.

## Safe integration and verification

```sh
cd bridge
npm ci
npm run typecheck
npm test
npm run build
bin/pebble voice diagnose
```

Run the last command only against your intended private bridge config (`XDG_CONFIG_HOME` selects the parent of the `agentpebble` directory). It does not need Whisper or a device. It uses configured read-only T3 credentials,
opens temporary subscriptions, attempts recent context, and GETs at most three configured light
states. It never loads an operate credential or calls HA services, regardless of the mutation setting.
Normal T3 read-credential renewal may occur. Output is counts/availability flags in configuration
order, without identifiers or content. It waits four seconds for initial synchronization and has a
12-second overall budget; slow/offline environments can report unavailable. It is an integration
probe, not a guarantee of speech accuracy or successful physical actuation.

Then use a device with voice enabled to ask a named project question from Home, repeat it with an
environment qualifier if needed, and check a configured light while a T3 task is focused. Keep
`allowVoiceMutations` false until read-only routing is verified. For a live mutation test, explicitly
enable it and grant that device voice permission; test one absolute command and read state afterward.
The parent operator owns all real config, credentials, device connection and deployment.

Automated tests inject HA transport/token access and T3 context sources. They cover ambiguity,
allowlists, structured proposal validation, grant revocation at dispatch, cancellation/timeouts,
unknown outcomes without retries, bounded multi-environment lookups, focused-home routing, and the
clipped-transcript hazard. Unit tests do not establish device microphone accuracy, actual HA access,
or remote T3 availability. Existing T3 adapter/RPC tests cover the subscription transport.
