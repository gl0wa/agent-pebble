import { createHash, createHmac, timingSafeEqual } from "node:crypto";
import { request, type IncomingMessage, type OutgoingHttpHeaders } from "node:http";
import { Readable } from "node:stream";
import { pipeline } from "node:stream/promises";
import { CliError } from "../config.js";
import { record } from "../core/protocol.js";
import { KEY, V2_ID, hex } from "./registry.js";

type ManagementRoute = "/info" | "/ota" | "/reboot";
type Flags = "-" | "allow-downgrade";
type Pair = { bridge_id: string; device_id: string; k_admin: string };
type Progress = (sent: number, total: number) => void;

const MAX_RESPONSE = 16 * 1024;
const CHUNK_BYTES = 64 * 1024;
const EMPTY = Buffer.alloc(0);

export function sha256(bytes: Buffer | string): string {
  return createHash("sha256").update(bytes).digest("hex");
}

function mac(pair: Pair, input: string): string {
  return createHmac("sha256", Buffer.from(pair.k_admin, "hex")).update(input).digest("hex");
}

function validMac(actual: unknown, expected: string): boolean {
  return typeof actual === "string" && KEY.test(actual) &&
    timingSafeEqual(Buffer.from(actual, "hex"), Buffer.from(expected, "hex"));
}

export function challengeMac(pair: Pair, nonce: string, challenge: string): string {
  return mac(pair, ["pebble/v2/http/challenge", pair.bridge_id, pair.device_id, nonce, challenge].join("\n"));
}

export function signRequest(pair: Pair, challenge: string, route: ManagementRoute, body: Buffer, flags: Flags) {
  const digest = sha256(body);
  const canonical = ["pebble/v2/http/request", pair.bridge_id, pair.device_id, challenge,
    "POST", route, body.length, digest, flags].join("\n");
  const signature = mac(pair, canonical);
  return {
    requestHash: sha256(canonical),
    headers: {
      authorization: `Pebble-HMAC id=${pair.device_id},challenge=${challenge},sig=${signature}`,
      "x-content-sha256": digest,
      "x-pebble-flags": flags,
      "content-length": body.length,
    },
  };
}

export function responseMac(pair: Pair, requestHash: string, status: number, body: Buffer): string {
  return mac(pair, ["pebble/v2/http/response", requestHash, status, sha256(body)].join("\n"));
}

async function readResponse(response: IncomingMessage) {
  const names = new Set<string>();
  for (let i = 0; i < response.rawHeaders.length; i += 2) {
    const name = response.rawHeaders[i]!.toLowerCase();
    if (name === "content-encoding" || name === "transfer-encoding" ||
        (names.has(name) && (name === "content-length" || name === "x-pebble-mac"))) {
      response.destroy();
      throw new CliError("Invalid device HTTP response headers");
    }
    names.add(name);
  }
  const length = response.headers["content-length"];
  if (typeof length !== "string" || !/^(?:0|[1-9][0-9]*)$/u.test(length) || Number(length) > MAX_RESPONSE) {
    response.destroy();
    throw new CliError("Invalid device HTTP response length");
  }
  const chunks: Buffer[] = [];
  let received = 0;
  for await (const chunk of response) {
    received += chunk.length;
    if (received > Number(length)) throw new CliError("Invalid device HTTP response length");
    chunks.push(chunk);
  }
  if (!response.complete || received !== Number(length) || !response.statusCode) {
    throw new CliError("Incomplete device HTTP response");
  }
  return { status: response.statusCode, body: Buffer.concat(chunks, received), mac: response.headers["x-pebble-mac"] };
}

async function exchange(base: URL, route: ManagementRoute | "/challenge", method: "GET" | "POST",
  headers: OutgoingHttpHeaders, body: Buffer, progress?: Progress) {
  const timeout = route === "/ota" ? 120_000 : 5000;
  const http = request(new URL(route, base), {
    method, headers, agent: false, maxHeaderSize: 4096, signal: AbortSignal.timeout(timeout),
  });
  http.setTimeout(route === "/ota" ? 15000 : timeout, () => http.destroy());
  const response = new Promise<Awaited<ReturnType<typeof readResponse>>>((resolve, reject) => {
    http.once("error", reject);
    http.once("response", (message) => readResponse(message).then(resolve, reject));
  });
  function* chunks() {
    for (let offset = 0; offset < body.length; offset += CHUNK_BYTES) {
      const end = Math.min(offset + CHUNK_BYTES, body.length);
      yield body.subarray(offset, end);
      progress?.(end, body.length);
    }
  }
  try {
    if (progress) {
      const [reply] = await Promise.all([response, pipeline(Readable.from(chunks()), http)]);
      return reply;
    }
    http.end(body.length ? body : undefined);
    return await response;
  } catch (error) {
    if (error instanceof CliError) throw error;
    throw new CliError("Device HTTP request failed or timed out");
  } finally {
    http.destroy();
  }
}

function json(body: Buffer): Record<string, unknown> {
  try {
    const value: unknown = JSON.parse(body.toString("utf8"));
    if (!value || typeof value !== "object" || Array.isArray(value)) throw new Error();
    return record(value);
  } catch {
    throw new CliError("Device returned invalid management JSON");
  }
}

export async function manage(base: URL, pair: Pair, route: ManagementRoute, body: Buffer = EMPTY,
  flags: Flags = "-", progress?: Progress): Promise<Record<string, unknown>> {
  const nonce = hex(16);
  const input = Buffer.from(JSON.stringify({ nonce }));
  const reply = await exchange(base, "/challenge", "POST",
    { "content-length": input.length, "content-type": "application/json" }, input);
  if (reply.status !== 200) throw new CliError("The device refused the management challenge");
  const { challenge, mac } = json(reply.body);
  if (typeof challenge !== "string" || !V2_ID.test(challenge) || !validMac(mac, challengeMac(pair, nonce, challenge))) {
    throw new CliError("Could not authenticate the device challenge");
  }

  const { headers, requestHash } = signRequest(pair, challenge, route, body, flags);
  const response = await exchange(base, route, "POST", {
    ...headers, "content-type": route === "/ota" ? "application/octet-stream" : "application/json",
  }, body, progress);
  if (!validMac(response.mac, responseMac(pair, requestHash, response.status, response.body))) {
    throw new CliError("Could not authenticate the device response");
  }
  if (response.status !== 200) throw new CliError(`Device management request was rejected (HTTP ${response.status})`);
  return json(response.body);
}

export async function legacyUpload(base: URL, id: string, token: string, artifact: Buffer, progress: Progress) {
  const authorization = `Bearer ${token}`;
  const info = await exchange(base, "/info", "GET", { authorization }, EMPTY);
  if (info.status !== 200 || json(info.body).device !== id) throw new CliError("Could not verify the legacy device identity");
  const result = await exchange(base, "/ota", "POST", {
    authorization, "content-length": artifact.length, "content-type": "application/octet-stream",
  }, artifact, progress);
  if (result.status !== 200) throw new CliError(`Legacy device rejected OTA (HTTP ${result.status})`);
  return json(result.body);
}
