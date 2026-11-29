import { truncate } from "../../core/limits.js";
import { opaqueId } from "../../core/notifications.js";
import { array, record, string } from "../../core/protocol.js";
import { redact, redactedSummary } from "../../core/redact.js";
import type { RequestOption } from "../../core/protocol.js";
import type { RespondCommand } from "./rpc.js";

type Choice = RequestOption & Pick<RespondCommand, "decision" | "answers">;
const APPROVAL_KINDS = new Set(["command", "file-read", "file-change", "mcp-elicitation", "permission"]);
const APPROVAL_CHOICES = [
  { id: "accept", label: "Approve", decision: "accept" },
  { id: "decline", label: "Deny", decision: "decline" },
] as const;

interface RequestContext { summary: string; detail: string; context?: string }

interface Pending {
  kind: string;
  capability: string;
  kindInstance: string;
}

export class ThreadRequests {
  private readonly pending = new Map<string, Pending>();
  private readonly items = new Map<string, { kind: string; choices: Choice[]; presentation?: RequestContext; question?: { id: string; context: string } }>();

  update(values: unknown[]): void {
    for (const value of values) {
      const item = record(value);
      if (item.kind === "snapshot") {
        const projection = record(item.projection);
        this.pending.clear();
        this.items.clear();
        for (const request of array(projection.runtimeRequests)) this.updateRequest(record(request));
        for (const turnItem of array(projection.turnItems).map(record)) {
          if (this.pending.has(string(turnItem.requestId))) this.updateItem(turnItem);
        }
      } else if (item.kind === "event") {
        const event = record(item.event);
        const payload = record(event.payload);
        if (event.type === "runtime-request.updated") this.updateRequest(payload);
        else if (event.type === "turn-item.updated") this.updateItem(payload);
      }
    }
  }

  choices(id: string, kind: string): readonly Choice[] {
    const request = this.pending.get(id);
    if (request?.kind !== kind) return [];
    const { capability } = request;
    if (!this.presentation(id)?.context) return [];
    if (kind === "user_input" && (capability === "live" || capability === "message")) return this.items.get(id)?.choices ?? [];
    if (APPROVAL_KINDS.has(kind) && capability === "live") {
      return this.items.get(id)?.choices ?? [];
    }
    return [];
  }

  presentation(id: string): RequestContext | undefined {
    const pending = this.pending.get(id);
    const item = this.items.get(id);
    if (!pending || !item?.presentation || pending.kind !== item.kind) return;
    const { context, ...fields } = item.presentation;
    return { ...fields, context: context && opaqueId("c", pending.kindInstance, context) };
  }

  isPending(id: string): boolean { return this.pending.has(id); }

  hasQuestionContext(id: string): boolean {
    return this.pending.get(id)?.kind === "user_input" && this.items.has(id);
  }

  freeText(id: string): { id: string; context: string } | undefined {
    const request = this.pending.get(id);
    if (request?.kind === "user_input" && (request.capability === "live" || request.capability === "message")) {
      const question = this.items.get(id)?.question;
      if (question) return { ...question, context: opaqueId("q", request.kindInstance, question.context) };
    }
  }

  private updateRequest(request: Record<string, unknown>): void {
    const id = string(request.id);
    if (!id) return;
    if (request.status === "pending") {
      this.pending.set(id, {
        kind: string(request.kind), capability: string(record(request.responseCapability).type),
        kindInstance: opaqueId("r", JSON.stringify([request.id, request.kind, request.createdAt, request.nodeId,
          request.providerTurnId, request.nativeRequestRef, request.responseCapability])),
      });
    } else {
      this.pending.delete(id);
      this.items.delete(id);
    }
  }

  private updateItem(item: Record<string, unknown>): void {
    const id = string(item.requestId);
    if (!id) return;
    if (item.type === "approval_request") {
      const options = Array.isArray(item.options) ? item.options : undefined;
      const choices = APPROVAL_CHOICES.filter(({ decision }) =>
        item.options === undefined || options?.some((option) => record(option).decision === decision));
      const kind = string(item.requestKind);
      const verb = kind === "command" ? "Run" : kind === "file-change" ? "Edit" : kind === "file-read" ? "Read" : "";
      const prompt = string(item.prompt).trim();
      const detail = [prompt, string(item.reason)].filter(Boolean).join(" — ");
      const presentation = project(verb, prompt, detail, item,
        Boolean(prompt && verb && !item.fullAccessOverride && !item.deferredWork));
      this.items.set(id, { kind, choices, presentation });
    } else if (item.type === "user_input_request") {
      const questions = array(item.questions);
      const question = record(questions[0]);
      const questionId = string(question.id);
      const prompt = string(question.question);
      const freeText = questions.length === 1 && Array.isArray(question.options) && !question.options.length &&
        question.multiSelect !== true && question.allowCustomAnswer !== false && questionId && prompt.trim();
      const detail = [string(question.header), prompt, ...array(question.options).map((value) => {
        const option = record(value);
        return [string(option.label), string(option.description), string(option.preview)].filter(Boolean).join(": ");
      })].filter(Boolean).join(" · ");
      const presentation = project("Question", prompt, detail, question, questions.length === 1 && !item.deferredWork);
      if (questions.length !== 1) {
        this.items.set(id, { kind: "user_input", choices: [] });
      } else {
        this.items.set(id, {
          kind: "user_input", choices: questionChoices(id, questions), presentation,
          question: freeText && presentation?.context ? { id: questionId, context: presentation.context } : undefined,
        });
      }
    }
    if (this.items.size > 4096) this.items.delete(this.items.keys().next().value!);
  }
}

function project(verb: string, target: string, raw: string, snapshot: unknown, complete: boolean): RequestContext | undefined {
  if (!raw || !target || !verb) return;
  const detail = redact(raw);
  const visible = raw.replace(/[\x00-\x1f\x7f-\x9f]/gu, " ");
  // Any redacted or truncated scope may change the decision. Keep its projection read-only.
  const context = complete && detail === visible && Buffer.byteLength(detail) <= 280 &&
    !/(?:\.\.\.|…|\[truncated\])/iu.test(detail) ? opaqueId("c", JSON.stringify(snapshot)) : undefined;
  return { summary: redactedSummary(`${verb}: ${target}`), detail: truncate(detail, 280), context };
}

function questionChoices(request: string, input: unknown): Choice[] {
  const questions = array(input);
  const question = record(questions[0]);
  const id = string(question.id);
  const options = array(question.options);
  // A v1.1 device sends one option, so only one single-select answer can be represented.
  if (questions.length !== 1 || !id || question.multiSelect === true || !options.length || options.length > 4) return [];
  const choices = options.map((option) => {
    const raw = record(option);
    const label = string(raw.label);
    const value = string(raw.value, string(raw.label).trim());
    return { id: opaqueId("o", request, id, value, label), label, answers: { [id]: value } };
  });
  return choices.every(({ label, answers }) => label.trim() && truncate(label, 16) === label && answers[id]) &&
    new Set(choices.map(({ label }) => label)).size === choices.length &&
    new Set(choices.map(({ answers }) => answers[id])).size === choices.length ? choices : [];
}
