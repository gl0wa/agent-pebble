import { mkdtemp, rm, writeFile } from "node:fs/promises";
import type { IncomingMessage, ServerResponse } from "node:http";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { isProvider } from "../adapters/standalone/events.js";
import { setAdapterHooks } from "../cli/adapters.js";
import { importLinkedEnvironments, pairEnvironmentWithCode, removeEnvironment } from "../cli/config.js";
import { MAX_IMAGE, uploadFirmware } from "../cli/ota.js";
import { setupVoice } from "../cli/voice.js";
import { CliError } from "../config.js";
import { readConfig, saveConfig } from "../core/config.js";
import { array, integer, record, string } from "../core/protocol.js";
import { redact } from "../core/redact.js";
import { controlRequest } from "../device/control.js";
import { decodeCrashReport, listCrashReports } from "../device/crashes.js";
import { DEVICE_ID, type DeviceRegistry } from "../device/registry.js";
import { LOG_LEVELS } from "../device/server.js";
import { auditUI } from "./audit.js";
import { body, boolField, fields, inputs, textField } from "./input.js";
import { controlValue, overview, settings } from "./overview.js";
import { json, UIError } from "./server.js";
import type { Crash, Progress } from "./types.js";

function crashList(dir: string): Crash[] {
  return listCrashReports(dir).map(({ id, crash }) => ({
    id, device: DEVICE_ID.test(string(crash.device)) ? string(crash.device) : "",
    at: integer(crash.at) ?? 0, reason: redact(string(crash.reason)), fw: redact(string(crash.fw)),
    task: redact(string(crash.task)), pc: redact(string(crash.pc)), bt: array(crash.bt).map((addr) => redact(string(addr))),
  }));
}

function updateSettings(dir: string, patch: Record<string, unknown>): void {
  const config = readConfig(dir);
  saveConfig(dir, {
    ...config,
    device: patch.device === undefined ? config.device : { ...config.device, ...fields(patch.device, Object.keys(config.device)) },
    respond: patch.respond === undefined ? config.respond : { enabled: patch.respond },
    voice: patch.voice === undefined ? config.voice : { ...config.voice, enabled: patch.voice },
    adapters: patch.adapters === undefined ? config.adapters :
      { ...config.adapters, ...fields(patch.adapters, ["claude", "codex", "t3Linked"]) },
    quotas: patch.codexAppServer === undefined ? config.quotas :
      { codexAppServer: patch.codexAppServer === null ? undefined : patch.codexAppServer },
  });
}

function failure(error: unknown): string {
  return error instanceof CliError || error instanceof UIError ? error.message : "The settings operation failed.";
}

async function withAudit<T>(dir: string, action: string, callback: () => T | Promise<T>): Promise<T> {
  auditUI(dir, action, "started");
  let result: T;
  try {
    result = await callback();
  } catch (error) {
    auditUI(dir, action, "failed");
    if (error instanceof CliError) throw new UIError(400, failure(error));
    throw error;
  }
  auditUI(dir, action, "ok");
  return result;
}

async function progress(res: ServerResponse, work: (report: (sent: number, total: number) => void) => Promise<void>) {
  const send = (event: Progress) => {
    if (!res.destroyed) res.write(JSON.stringify(event) + "\n");
  };
  res.writeHead(200, { "Content-Type": "application/x-ndjson; charset=utf-8" });
  let previous = -1;
  const report = (sent: number, total: number) => {
    const percent = Math.floor(sent * 100 / total);
    if (percent <= previous) return;
    previous = percent;
    send({ percent });
  };
  report(0, 1);
  try {
    await work(report);
    send({ ok: true });
  } catch (error) {
    send({ error: failure(error) });
  } finally {
    res.end();
  }
}

async function uploadElf(req: IncomingMessage, dir: string, id: string): Promise<{ decoded: string }> {
  const elf = await body(req, "application/octet-stream", 64 * 1024 * 1024);
  if (elf.subarray(0, 4).toString("hex") !== "7f454c46") throw new UIError(400, "Select the ELF from the crashed firmware build.");
  const temporary = await mkdtemp(join(tmpdir(), "pebble-crash-"));
  try {
    const path = join(temporary, "firmware.elf");
    await writeFile(path, elf, { flag: "wx", mode: 0o600 });
    return { decoded: (await decodeCrashReport(dir, id, path) ?? "")
      .split("\n").map(redact).join("\n") };
  } finally {
    await rm(temporary, { recursive: true, force: true });
  }
}

async function followLogs(dir: string, registry: DeviceRegistry, res: ServerResponse, url: URL, signal: AbortSignal) {
  const device = url.searchParams.get("device");
  const level = url.searchParams.get("level") ?? undefined;
  const tag = url.searchParams.get("tag") ?? undefined;
  if (!device || !registry.read().has(device) || (level !== undefined && !LOG_LEVELS.includes(level)) ||
      (tag !== undefined && (tag.length > 80 || /\p{Cc}/u.test(tag)))) {
    throw new UIError(400, "Choose a registered device and valid log filters.");
  }
  if (!await controlValue(dir, "devices").catch(() => undefined)) throw new UIError(503, "The bridge is offline.");
  signal.throwIfAborted();
  res.writeHead(200, { "Content-Type": "text/event-stream; charset=utf-8" });
  res.write(": connected\n\n");
  const stop = new AbortController();
  res.once("close", () => stop.abort());
  const heartbeat = setInterval(() => {
    if (res.writableLength > 1024 * 1024) stop.abort();
    else res.write(": keepalive\n\n");
  }, 15_000).unref();
  const since = Math.max(0, Number(reqLastEvent(url)) || 0);
  try {
    for await (const line of controlRequest(dir, { command: "logs", device, level, tag, since },
      AbortSignal.any([signal, stop.signal]))) {
      const row = record(line);
      if (res.writableLength > 1024 * 1024) break;
      const data = { at: integer(row.at), lvl: string(row.lvl), tag: redact(string(row.tag)), msg: redact(string(row.msg)) };
      res.write(`data: ${JSON.stringify(data)}\n\n`);
    }
  } finally {
    clearInterval(heartbeat);
    res.end();
  }
}

function reqLastEvent(url: URL): number {
  const since = url.searchParams.get("since");
  return since && /^\d{1,12}$/u.test(since) ? Number(since) : 0;
}

export function settingsAPI(dir: string, registry: DeviceRegistry) {
  const inFlight = new Set<string>();
  let logStreams = 0;

  async function exclusive<T>(action: string, work: () => Promise<T>): Promise<T> {
    if (inFlight.has(action)) throw new UIError(409, "An operation of this type is already in progress.");
    inFlight.add(action);
    try { return await work(); } finally { inFlight.delete(action); }
  }

  return async (req: IncomingMessage, res: ServerResponse, url: URL, signal: AbortSignal) => {
    const [, api, section, id, operation, ...extra] = url.pathname.split("/");
    if (api !== "api" || extra.length) throw new UIError(404, "Settings route unavailable.");
    if (req.method === "GET" && id === undefined) {
      if (section === "settings") return json(res, 200, settings(dir));
      if (section === "overview") return json(res, 200, await overview(dir, registry));
      if (section === "crashes") return json(res, 200, crashList(dir));
      if (section === "logs") {
        if (logStreams >= 8) throw new UIError(429, "Too many open log streams.");
        logStreams++;
        try { return await followLogs(dir, registry, res, url, signal); }
        finally { logStreams--; }
      }
    }
    if (req.method === "PUT" && section === "settings" && id === undefined) {
      const patch = await inputs(req, ["device", "respond", "voice", "adapters", "codexAppServer"]);
      await withAudit(dir, "settings.update", () => updateSettings(dir, patch));
      return json(res, 200, settings(dir));
    }
    if (req.method === "DELETE" && section === "environments" && id && operation === undefined) {
      await withAudit(dir, "environment.remove", () => removeEnvironment(dir, id));
      return json(res, 200, { ok: true });
    }
    if (req.method === "POST" && section === "environments" && operation === undefined) {
      if (id === "pair") {
        const data = await inputs(req, ["id", "url", "name", "scope", "code"]);
        const scope = data.scope;
        if (scope !== "read" && scope !== "operate") throw new UIError(400, "Choose a pairing scope.");
        await exclusive("environment.pair", () => withAudit(dir, "environment.pair", () =>
          pairEnvironmentWithCode(dir, {
            id: textField(data.id), url: textField(data.url), name: data.name === undefined ? undefined : textField(data.name), scope,
          }, () => textField(data.code))));
        return json(res, 200, { ok: true });
      }
      if (id === "import-linked") {
        const data = await inputs(req, ["confirmed", "operate"]);
        if (data.confirmed !== true) throw new UIError(400, "Confirm the full-access link warning first.");
        const result = await exclusive("environment.import-linked", () => withAudit(dir, "environment.import-linked",
          () => importLinkedEnvironments(dir, boolField(data.operate))));
        return json(res, 200, result);
      }
    }
    if (section === "devices" && id && DEVICE_ID.test(id)) {
      if (req.method === "DELETE" && operation === undefined) {
        await withAudit(dir, "device.revoke", () => registry.revoke(id));
        return json(res, 200, { ok: true });
      }
      if (req.method === "PUT" && operation === "label") {
        const data = await inputs(req, ["label"]);
        await withAudit(dir, "device.rename", () => registry.rename(id, textField(data.label)));
        return json(res, 200, { ok: true });
      }
      if (req.method === "PUT" && operation === "grants") {
        const data = await inputs(req, ["grant", "enabled"]);
        const grant = data.grant;
        if (grant !== "voice" && grant !== "respond") throw new UIError(400, "Choose the voice or respond grant.");
        const grants = await withAudit(dir, "device.grant", () => registry.setGrant(id, grant, boolField(data.enabled)));
        return json(res, 200, { grants });
      }
      if (req.method === "POST" && operation === "ota") {
        return exclusive("device.ota", async () => {
          const device = registry.read().get(id);
          if (!device || "legacy" in device) throw new UIError(400, "OTA requires a registered transport v2 device.");
          const artifact = await body(req, "application/octet-stream", MAX_IMAGE);
          if (artifact[0] !== 0xe9) throw new UIError(400, "Select an ESP firmware binary.");
          signal.throwIfAborted();
          await progress(res, (report) => withAudit(dir, "device.ota",
            () => uploadFirmware({ target: id, dir, registry, progress: report }, artifact)));
        });
      }
    }
    if (req.method === "POST" && section === "voice" && id === "setup" && operation === undefined) {
      const { voice } = readConfig(dir);
      return exclusive("voice.setup", () => progress(res, (report) =>
        withAudit(dir, "voice.setup", () => setupVoice(dir, voice.model, report, signal))));
    }
    if (req.method === "PUT" && section === "hooks" && isProvider(id) && operation === undefined) {
      const data = await inputs(req, ["installed", "confirmed"]);
      if (data.confirmed !== true) throw new UIError(400, "Confirm the change to global agent settings first.");
      await withAudit(dir, "adapter.hooks", () => setAdapterHooks(dir, id, boolField(data.installed)));
      return json(res, 200, settings(dir));
    }
    if (req.method === "POST" && section === "crashes" && id && operation === "decode") {
      if (!/^([a-f0-9]{32}|pebble-[a-f0-9]{4})-\d{1,12}\.json$/u.test(id)) {
        throw new UIError(400, "Invalid crash report ID.");
      }
      const result = await exclusive("crash.decode", () => withAudit(dir, "crash.decode", () => uploadElf(req, dir, id)));
      return json(res, 200, result);
    }
    throw new UIError(404, "Settings route unavailable.");
  };
}
