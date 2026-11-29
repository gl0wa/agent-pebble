import { createReadStream } from "node:fs";
import { stat } from "node:fs/promises";
import { request } from "node:http";
import type { IncomingMessage } from "node:http";
import { isIP } from "node:net";
import { Transform } from "node:stream";
import { pipeline } from "node:stream/promises";
import { fileURLToPath } from "node:url";
import { record } from "../core/protocol.js";
import { BridgeUnavailable, controlRequest } from "../device/control.js";
import type { DeviceRecord, DeviceRegistry } from "../device/registry.js";
import { CliError } from "../config.js";

const DEFAULT_BIN = fileURLToPath(new URL("../../../firmware/build/agentpebble.bin", import.meta.url));

function address(host: string): URL {
  try {
    if (!/^(?:[a-z\d.-]+|\[[a-f\d:]+\])(?::\d+)?$/iu.test(host) && isIP(host) !== 6) throw new Error();
    return new URL(`http://${isIP(host) === 6 ? `[${host}]` : host}`);
  } catch {
    throw new CliError("Use a device ID, hostname or IP address for OTA");
  }
}

function chooseDevice(target: string, devices: ReadonlyMap<string, DeviceRecord>, live: Map<string, string>) {
  const named = target.toLowerCase().replace(/\.local\.?$/u, "");
  const known = devices.get(named);
  if (known) return { id: named, device: known, host: live.get(named) ?? `${named}.local` };

  const url = address(target);
  const host = url.hostname.replace(/^\[|\]$/gu, "");
  const matches = [...devices].filter(([id, device]) => host === (live.get(id) ?? ("legacy" in device ? device.host : undefined)));
  const entry = matches.length === 1 ? matches[0] : devices.size === 1 ? devices.entries().next().value : undefined;
  if (!entry) throw new CliError("Could not select one registered device for OTA. Use its device ID.");
  return { id: entry[0], device: entry[1], host: target };
}

async function responseObject(response: IncomingMessage): Promise<Record<string, unknown>> {
  let data = "";
  for await (const chunk of response.setEncoding("utf8")) {
    data += chunk;
    if (data.length > 16 * 1024) throw new CliError("Device HTTP response was too large");
  }
  try {
    return record(JSON.parse(data));
  } catch {
    return {};
  }
}

async function deviceToken(base: URL, id: string, device: DeviceRecord): Promise<string> {
  if ("legacy" in device) {
    const { token } = device;
    let response: Response;
    try {
      response = await fetch(new URL("/info", base), {
        redirect: "error",
        headers: { authorization: `Bearer ${token}` },
        signal: AbortSignal.timeout(5000),
      });
    } catch {
      throw new CliError("Could not reach the device HTTP API");
    }
    if (response.status === 401) {
      await response.body?.cancel();
      throw new CliError("Device rejected its registered OTA credentials");
    }
    if (!response.ok) {
      await response.body?.cancel();
      throw new CliError(`Device info returned HTTP ${response.status}`);
    }
    const info = record(await response.json().catch(() => ({})));
    if (info.device !== id) throw new CliError("Device reported an unexpected identity");
    return token;
  }
  throw new CliError("Device rejected its registered OTA credentials");
}

export async function ota(input: {
  target: string; bin?: string; dir: string; registry: DeviceRegistry;
  progress: (sent: number, total: number) => void;
}): Promise<void> {
  const bin = input.bin ?? DEFAULT_BIN;
  const file = await stat(bin).catch(() => undefined);
  if (!file?.isFile() || !file.size) throw new CliError("Firmware binary is missing or empty. Build firmware or pass --bin.");

  const live = new Map<string, string>();
  try {
    for await (const response of controlRequest(input.dir, { command: "devices" })) {
      if (!Array.isArray(response)) break;
      for (const value of response) {
        const row = record(value);
        if (row.connected === true && typeof row.id === "string" && typeof row.host === "string" && isIP(row.host)) {
          live.set(row.id, row.host);
        }
      }
    }
  } catch (error) {
    if (!(error instanceof BridgeUnavailable)) throw error;
  }

  const target = chooseDevice(input.target, input.registry.read(), live);
  const base = address(target.host);
  const token = await deviceToken(base, target.id, target.device);
  const upload = request(new URL("/ota", base), {
    method: "POST",
    headers: {
      authorization: `Bearer ${token}`,
      "content-length": file.size,
      "content-type": "application/octet-stream",
    },
  });
  upload.setTimeout(15_000, () => upload.destroy(new Error("OTA request timed out")));
  const response = new Promise<{ status?: number; payload: Record<string, unknown> }>((resolve, reject) => {
    upload.once("error", reject);
    upload.once("response", (response) => {
      responseObject(response).then((payload) => resolve({ status: response.statusCode, payload }), reject);
    });
  });
  let sent = 0;
  const progress = new Transform({
    transform(chunk: Buffer, _encoding, callback) {
      sent += chunk.length;
      input.progress(sent, file.size);
      callback(null, chunk);
    },
  });
  try {
    const [result] = await Promise.all([
      response,
      pipeline(createReadStream(bin, { end: file.size - 1 }), progress, upload),
    ]);
    if (result.status !== 200 || result.payload.ok !== true) {
      throw new CliError(`Device OTA was rejected (HTTP ${result.status ?? "unknown"})`);
    }
  } catch (error) {
    upload.destroy();
    if (error instanceof CliError) throw error;
    throw new CliError("Firmware upload failed or timed out");
  }
}
