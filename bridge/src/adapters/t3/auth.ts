import { createHash, createPrivateKey, createPublicKey, generateKeyPairSync, randomUUID, sign } from "node:crypto";
import { readFileSync } from "node:fs";
import { isIPv4 } from "node:net";
import { CliError, readPrivateTokenFile, writePrivateFile } from "../../config.js";
import { record } from "../../core/protocol.js";

const ACCESS_TOKEN = "urn:ietf:params:oauth:token-type:access_token";
const BOOTSTRAP_TOKEN = "urn:t3:params:oauth:token-type:environment-bootstrap";
const TOKEN = /^[A-Za-z0-9._~+/=-]+$/u;
const RENEW_AHEAD_MS = 5 * 60_000;
export const T3_TIMEOUT_MS = 5000;

export type T3Scope = "orchestration:read" | "orchestration:operate";

interface PairedCredential {
  token: string;
  origin: string;
  scope: T3Scope;
  expires: number;
  privateKey?: string;
}

export type T3Credential = string | PairedCredential;

export function isLoopback(url: URL): boolean {
  const host = url.hostname;
  return host === "localhost" || host === "[::1]" || (isIPv4(host) && host.startsWith("127."));
}

export function allowsCredentials(url: URL): boolean {
  return url.protocol === "https:" || (url.protocol === "http:" && isLoopback(url));
}

function proof(url: URL, method: string, privateKey: string, token?: string): string {
  const key = createPrivateKey(privateKey);
  const jwk = createPublicKey(key).export({ format: "jwk" });
  const header = { typ: "dpop+jwt", alg: "ES256", jwk };
  const claims = {
    htu: url.origin + url.pathname, htm: method, jti: randomUUID(), iat: Math.floor(Date.now() / 1000),
    ...(token === undefined ? {} : { ath: createHash("sha256").update(token).digest("base64url") }),
  };
  const payload = [header, claims].map((item) => Buffer.from(JSON.stringify(item)).toString("base64url")).join(".");
  return `${payload}.${sign("sha256", Buffer.from(payload), { key, dsaEncoding: "ieee-p1363" }).toString("base64url")}`;
}

function requireCredentialTransport(url: URL): void {
  if (!allowsCredentials(url)) throw new CliError("Non-loopback T3 URLs require HTTPS");
}

export function authHeaders(url: URL, method: string, credential: T3Credential): Record<string, string> {
  requireCredentialTransport(url);
  if (typeof credential === "string") return { authorization: `Bearer ${credential}` };
  const { token } = credential;
  if (credential.origin !== url.origin) {
    throw new CliError("T3 pairing credential belongs to a different URL. Pair again for this URL.");
  }
  return credential.privateKey
    ? { authorization: `DPoP ${token}`, dpop: proof(url, method, credential.privateKey, token) }
    : { authorization: `Bearer ${token}` };
}

async function exchange(base: URL, scope: T3Scope, subject: string, privateKey: string, renewal: boolean, signal: AbortSignal) {
  requireCredentialTransport(base);
  const url = new URL("/oauth/token", base);
  const purpose = renewal ? "renewal" : "pairing";
  const body = new URLSearchParams({
    grant_type: "urn:ietf:params:oauth:grant-type:token-exchange",
    subject_token: subject,
    subject_token_type: renewal ? ACCESS_TOKEN : BOOTSTRAP_TOKEN,
    requested_token_type: ACCESS_TOKEN,
    ...(renewal ? {} : { scope, client_label: "AgentPebble" }),
  });
  let response: Response;
  try {
    response = await fetch(url, { method: "POST", headers: { dpop: proof(url, "POST", privateKey) }, body, redirect: "error", signal });
  } catch {
    throw new CliError(`T3 ${purpose} endpoint is unreachable`);
  }
  if (!response.ok) {
    await response.body?.cancel().catch(() => {});
    throw new CliError(`T3 ${purpose} returned HTTP ${response.status}`);
  }
  const result = record(await response.json().catch(() => undefined));
  const { access_token: token, issued_token_type: type, token_type: scheme, expires_in: ttl } = result;
  if (type !== ACCESS_TOKEN || (scheme !== "DPoP" && (renewal || scheme !== "Bearer")) ||
      typeof token !== "string" || token.length > 4096 || !TOKEN.test(token) ||
      typeof ttl !== "number" || !Number.isSafeInteger(ttl) || ttl <= 0 || !Number.isSafeInteger(Date.now() + ttl * 1000) ||
      result.scope !== scope) {
    throw new CliError(`T3 ${purpose} returned an invalid credential or a different scope`);
  }
  return { token, scope, origin: base.origin, expires: Date.now() + ttl * 1000,
    ...(scheme === "DPoP" ? { privateKey } : {}) } satisfies PairedCredential;
}

export async function pairT3(base: URL, scope: T3Scope, code: string): Promise<PairedCredential> {
  const { privateKey } = generateKeyPairSync("ec", { namedCurve: "prime256v1" });
  const pem = privateKey.export({ type: "pkcs8", format: "pem" }).toString();
  return exchange(base, scope, code, pem, false, AbortSignal.timeout(T3_TIMEOUT_MS));
}

export function saveCredential(path: string, credential: PairedCredential): void {
  writePrivateFile(path, JSON.stringify(credential) + "\n");
}

export function credentialReader(path: string, scope: T3Scope): (base: URL, signal: AbortSignal) => Promise<T3Credential> {
  let renewing: Promise<void> | undefined;
  return async (base, signal) => {
    requireCredentialTransport(base);
    const raw = await readPrivateTokenFile(path);
    if (TOKEN.test(raw)) return raw;
    const paired = decodeCredential(raw);
    if (paired.origin !== base.origin) {
      throw new CliError("T3 pairing credential belongs to a different URL. Pair again for this URL.");
    }
    if (paired.scope !== scope) throw new CliError("T3 pairing credential has the wrong scope");
    if (paired.privateKey && paired.expires - Date.now() <= RENEW_AHEAD_MS) {
      const key = paired.privateKey;
      renewing ??= (async () => {
        const renewed = await exchange(base, scope, paired.token, key, true,
          AbortSignal.any([signal, AbortSignal.timeout(T3_TIMEOUT_MS)]));
        // The CLI may have replaced or removed the credential while renewal was in flight.
        if (readFileSync(path, "utf8").trim() === raw) saveCredential(path, renewed);
      })().finally(() => { renewing = undefined; });
      try { await renewing; } catch {
        if (paired.expires <= Date.now()) throw new CliError("T3 credential expired and could not renew. Pair again if it remains offline.");
      }
      const latest = decodeCredential(await readPrivateTokenFile(path));
      if (latest.origin === base.origin && latest.scope === scope && latest.expires > Date.now()) return latest;
      throw new CliError("T3 credential changed or expired. Pair again if it remains offline.");
    }
    if (paired.expires <= Date.now()) throw new CliError("T3 credential expired. Pair again.");
    return paired;
  };
}

function decodeCredential(raw: string): PairedCredential {
  try {
    const { token, origin, scope, expires, privateKey } = record(JSON.parse(raw));
    if (typeof token === "string" && TOKEN.test(token) && typeof origin === "string" &&
        (scope === "orchestration:read" || scope === "orchestration:operate") &&
        typeof expires === "number" && Number.isSafeInteger(expires) &&
        (privateKey === undefined || typeof privateKey === "string")) {
      return { token, origin, scope, expires, privateKey };
    }
  } catch {
    // Keep token file contents out of errors.
  }
  throw new CliError("T3 credential file is invalid");
}
