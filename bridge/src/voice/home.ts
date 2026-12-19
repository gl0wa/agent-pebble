import { readPrivateFile } from "../config.js";
import { join, isAbsolute } from "node:path";

export interface Light { id: string; aliases: string[] }
export interface HomeConfig { enabled: boolean; allowVoiceMutations: boolean; url: string; tokenFile: string; lights: Light[] }
export type LightProposal = { target: string; action: "state" | "on" | "off"; brightness?: number };
export type HomeRoute = { proposal: LightProposal } | { reply: string };

export function validateHomeConfig(value: unknown): HomeConfig {
  const c = value as HomeConfig;
  if (!c || typeof c.enabled !== "boolean" || typeof c.allowVoiceMutations !== "boolean") throw new Error("Invalid home configuration");
  const url = new URL(c.url);
  if (url.protocol !== "https:" || url.username || url.password || url.search || url.hash || url.pathname !== "/") throw new Error("Home Assistant requires an HTTPS origin");
  if (typeof c.tokenFile !== "string" || !isAbsolute(c.tokenFile) || !Array.isArray(c.lights) || c.lights.length > 32) throw new Error("Invalid home configuration");
  const ids = new Set<string>();
  for (const light of c.lights) {
    if (!light || !/^light\.[a-z0-9_]{1,80}$/u.test(light.id) || ids.has(light.id) || !Array.isArray(light.aliases) || !light.aliases.length || light.aliases.length > 8 ||
      light.aliases.some(a => typeof a !== "string" || !/^[a-z][a-z0-9 ]{1,47}$/u.test(a))) throw new Error("Invalid light allowlist");
    ids.add(light.id);
  }
  return c;
}
export function readHomeConfig(dir: string): HomeConfig | undefined {
  try { return validateHomeConfig(JSON.parse(readPrivateFile(join(dir, "home-assistant.json"), 65536))); } catch { return undefined; }
}
export function readHomeToken(file: string): string {
  const token = readPrivateFile(file, 8192).trim();
  if (!token || /\s/u.test(token)) throw new Error("Invalid home token");
  return token;
}

/** Deliberately narrow grammar: parsing produces a proposal, never a service or URL. */
export function routeHome(text: string, config?: HomeConfig): HomeRoute | undefined {
  const input = text.toLowerCase().trim().replace(/[.!?]+$/u, "");
  const aliases = config?.lights.flatMap(l => l.aliases) ?? [];
  if (!/^(?:please )?(?:turn|switch|set|check|is|are|what is the state of|make|dim|brighten|toggle|do not|don't)\b/u.test(input)) return;
  if (!/\b(?:lights?|lamps?)\b/u.test(input) && !aliases.some(a => input.includes(a))) return;
  if (!config?.enabled) return { reply: "Home Assistant light control is not configured." };
  let target: string | undefined;
  let action: LightProposal["action"] = "state";
  let brightness: number | undefined;
  let m = input.match(/^(?:please )?(?:turn|switch) (?:the )?(.+?) (on|off)$/u);
  if (m) { target = m[1]; action = m[2] as "on" | "off"; }
  else if ((m = input.match(/^(?:please )?(?:turn|switch) (on|off) (?:the )?(.+)$/u))) { action = m[1] as "on" | "off"; target = m[2]; }
  else if ((m = input.match(/^(?:please )?set (?:the )?(.+?) to (\d{1,3})(?: percent|%)$/u))) { target = m[1]; action = "on"; brightness = Number(m[2]); }
  else if ((m = input.match(/^(?:what is the state of|check|is|are) (?:the )?(.+?)(?: on| off)?$/u))) target = m[1];
  if (!target || (brightness !== undefined && brightness > 100)) return { reply: "Say turn a named light on or off, set it to a percent, or check it. Compound and relative commands are not supported." };
  const matches = config.lights.filter(l => l.aliases.includes(target!));
  if (matches.length !== 1) return { reply: "Which configured light? Please repeat the full command with a unique light alias." };
  return { proposal: { target: matches[0]!.id, action, ...(brightness === undefined ? {} : { brightness }) } };
}

export class HomeAssistant {
  constructor(private readonly config: () => HomeConfig | undefined, private readonly request: typeof fetch = fetch,
    private readonly token: (file: string) => string = readHomeToken) {}
  route(text: string): HomeRoute | undefined { return routeHome(text, this.config()); }
  async execute(proposal: LightProposal, canMutate: () => boolean, signal: AbortSignal): Promise<string> {
    const c = this.config();
    if (!c?.enabled || !c.lights.some(l => l.id === proposal.target) || !["state", "on", "off"].includes(proposal.action) ||
      (proposal.brightness !== undefined && (proposal.action !== "on" || !Number.isInteger(proposal.brightness) || proposal.brightness < 0 || proposal.brightness > 100))) return "Invalid or unavailable light target.";
    const mutation = proposal.action !== "state";
    if (signal.aborted) return "Light request cancelled before dispatch.";
    if (mutation && (!c.allowVoiceMutations || !canMutate())) return "Spoken light changes are disabled or this device lacks the voice grant.";
    let sent = false;
    const controller = new AbortController();
    const timer = setTimeout(() => controller.abort(), 4000);
    const deadline = AbortSignal.any([signal, controller.signal]);
    const aborted = new Promise<never>((_resolve, reject) => {
      deadline.addEventListener("abort", () => reject(new Error("cancelled")), { once: true });
    });
    // Bound even an injected transport which fails to honor AbortSignal.
    aborted.catch(() => {});
    try {
      const token = this.token(c.tokenFile);
      const live = this.config();
      if (deadline.aborted || !live?.enabled || live.url !== c.url || live.tokenFile !== c.tokenFile ||
          !live.lights.some(light => light.id === proposal.target) || (mutation && (!live.allowVoiceMutations || !canMutate()))) {
        return "Light request cancelled before dispatch.";
      }
      const path = mutation ? `/api/services/light/turn_${proposal.action}` : `/api/states/${proposal.target}`;
      sent = mutation;
      const response = await Promise.race([this.request(new URL(path, c.url), { method: mutation ? "POST" : "GET", redirect: "error", signal: deadline,
        headers: { Authorization: `Bearer ${token}`, "Content-Type": "application/json" },
        ...(mutation ? { body: JSON.stringify({ entity_id: proposal.target, ...(proposal.brightness === undefined ? {} : { brightness_pct: proposal.brightness }) }) } : {}) }), aborted]);
      if (mutation) { void response.body?.cancel().catch(() => {}); return response.ok ? "The light command was accepted. State has not been verified." : "Light change outcome is unknown. Check its state before trying again."; }
      if (!response.ok) { void response.body?.cancel().catch(() => {}); return "Light state unavailable."; }
      const value = await Promise.race([readBoundedJson(response), aborted]) as { entity_id?: unknown; state?: unknown; attributes?: { brightness?: unknown } };
      if (value.entity_id !== proposal.target || !["on", "off", "unavailable", "unknown"].includes(String(value.state))) return "Light state unavailable.";
      const b = value.attributes?.brightness;
      return `The light is ${value.state}.${value.state === "on" && typeof b === "number" && b >= 0 && b <= 255 ? ` Brightness is ${Math.round(b / 255 * 100)} percent.` : ""}`;
    } catch { return sent ? "Light change outcome is unknown. Check its state before trying again." : "Light state unavailable or request cancelled."; }
    finally { clearTimeout(timer); controller.abort(); }
  }
}

async function readBoundedJson(response: Response): Promise<unknown> {
  const reader = response.body?.getReader();
  if (!reader) throw new Error("Empty response");
  const chunks: Uint8Array[] = [];
  let size = 0;
  try {
    while (true) {
      const { done, value } = await reader.read();
      if (done) break;
      size += value.byteLength;
      if (size > 65536) throw new Error("Response too large");
      chunks.push(value);
    }
    return JSON.parse(Buffer.concat(chunks).toString("utf8"));
  } finally { void reader.cancel().catch(() => {}); }
}
