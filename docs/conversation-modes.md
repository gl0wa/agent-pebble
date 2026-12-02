# Conversation modes (design proposal)

Status: **draft for feedback**. Nothing here is implemented yet.

Today's voice feature takes commands. The bridge transcribes speech, a keyword router picks *status*, *reply*,
*answer* or *new task*, and fixed sentences describe status. That works when you already know what to say. It
does not help when you want to understand a task, talk through a result or think out loud before deciding.

This proposal replaces command-taking with **conversations**. A conversation has a mode chosen from what the
device is showing. It keeps context across turns, and it **never changes anything by itself**. Every change
(answering a request, sending feedback to a task or starting a thread) is a *draft* that you confirm with a hold, as today.

## The companion

Conversation needs a language model, and the bridge has none today. The bridge gets a **companion**, a small
assistant with one job: to talk with you about your agents' work.

- **It reads but never acts.** The bridge builds a bounded *context pack* for each turn: the task's title,
  phase, the pending request, the last few turns of the thread and the subagent tree. The companion receives
  it as text. It has no tools and no T3 credentials, so a prompt injection in a transcript can make it say
  something wrong but cannot make it do anything.
- **It acts only through confirmed drafts.** A turn can return a reply and, optionally, an action draft:
  `respond` (an option for the pending request), `send` (text for the task), `start` (a new thread) or
  `none`. The device shows the draft, and the existing offer, grant and hold-to-confirm path executes it.
- **Pluggable backend.** We recommend running it as **headless CLI calls on the bridge host**
  (`claude -p` or `codex exec` with a fast model, no tools, read-only). It uses your existing subscription,
  adds no API keys, and keeps companion chatter out of your T3 thread list. An alternative is a dedicated
  T3 companion thread, which is visible and auditable in T3 but clutters it and is slower.
- **Latency budget.** About 0.5 s to transcribe, 1–3 s for the model's first sentence and about 0.5 s of TTS.
  The device shows "thinking", and replies are spoken sentence by sentence as they stream in.

## Modes

The device picks the mode from where you are when you start talking. You can switch by saying so
("let's just chat", "back to the task").

| Mode | When | What the companion does | Typical end |
|---|---|---|---|
| **Brief** | A task needs attention (approval, question or a hit limit). | A **pre-generated** 1–3 sentence spoken explanation is ready the moment the card appears: what the agent wants, why, and the risk ("Claude wants to run the unit tests in pebble-fw before flashing. Read-only, low risk."). You can ask follow-ups ("what else did it change?"). | You say "approve", "deny" or an answer. This becomes a **respond draft**: hold to confirm. |
| **Debrief** | A task has settled (completed, failed or idle after its turn). | A prepared summary of what was done, what was verified and what is left open. Then you talk it through: questions, doubts, ideas. | "Tell it to…" or "send that". The companion **compiles the discussion into one crisp instruction**, which becomes a **send draft**. Confirming it puts the task back into *working*. |
| **Check-in** | A task is running. | On demand: "what's it doing?" or "how far along?". It answers from the latest activity and the subagent progress. | Usually nothing. "Tell it to also…" becomes a **send draft** (queued for the next turn, so it never interrupts). |
| **Catch-up** | From Home, with no task focused. | Triage across all tasks and environments: "two need you, one finished, Codex is at 85% of its 5-hour quota". It suggests where to go next. | It hands off: "open the first one" switches to *Brief* or *Debrief* on that task. |
| **Plan** | You say "new task…" or "I want to…". | It brainstorms with you, asks clarifying questions and picks the project. | It drafts a title and prompt for a **start draft**. |
| **Chat** | You say "just chat", or anything unrelated to your tasks. | A general conversation, with no task context sent. | Nothing, unless it turns into *Plan*. |

**Conversation state.** A conversation stays open for about 60 s after the last reply, so the next
push-to-talk continues it. Leaving the screen, or the timeout, ends it. Pre-generated briefs and debriefs are
cached per request or turn and invalidated when the task changes.

## Feedback: voice and text

- **Text is always shown.** The device shows each reply as a scrollable card with the mode chip
  (BRIEF, DEBRIEF, CHAT…) and, when there is one, the draft with its hold button.
- **Voice follows sound settings.** Replies are spoken unless quiet hours or mute apply. When they do, the
  reply is text only, as today.
- **Phase 1 keeps the voice we have** (macOS `say` or `espeak-ng`). A local neural voice (for example Piper)
  is a separate later step. It matters for "conversation" to feel natural, but it is independent.
- **Tap to skip.** A tap stops playback. Push-to-talk while it is speaking stops it and starts recording
  (barge-in).

## Safety and privacy

- **No new authority.** Drafts use the existing offers, grants, operate credentials and hold-to-confirm.
  Voice approvals need **both** the `voice` and `respond` grants.
- **Bounded context.** Context packs are size-capped and redacted with the existing redactor. Chat mode sends
  no task context at all.
- **Local data.** Companion prompts and replies stay on the bridge host (and your model provider, as with any
  agent use). The device gets only the text it shows. Audit lines record mode, action and outcome, never the content.
- **Cost control.** Briefs are generated only for requests the device actually shows, debriefs only for the
  focused task, and both use a small, fast model. Config: `companion.enabled`, `companion.backend`,
  `companion.model` and `companion.prefetch`.

## Protocol sketch (v1.3)

- `voice.start` gains an optional `conv` (the conversation id to continue).
- New bridge → device frames:
  - `conv.reply`: `{id, mode, text, draft?: {action, label, text, offer}}`, streamed as `conv.delta` chunks for
    long replies;
  - `conv.brief`: `{task, text}`, pushed ahead of time so *Brief* is instant;
  - `conv.end`.
- `voice.confirm` executes a draft exactly as it executes today's transcript actions.

## Phasing

1. **Companion and Brief/Debrief, text and voice.** The headless backend, context packs, the Brief prefetch,
   Debrief, the multi-turn conversation screen, and respond and send drafts.
2. **Catch-up, Check-in and Plan,** including start drafts and the hand-off between modes.
3. **Chat,** a neural local voice, streaming TTS and barge-in.

## Open questions for you

1. **Backend:** headless CLI on the host (recommended), or a visible T3 companion thread?
2. **Model:** a fast one (Haiku or a Codex mini) for everything, or a fast model for briefs and a stronger one
   for debriefs?
3. **Prefetch:** auto-generate a brief for **every** attention card (instant, uses some quota), or only when
   you open the card (about 2 s wait)?
4. **Voice approvals:** should "approve" by voice be allowed at all (still with a hold), or should voice stay
   explain-only for approvals?
