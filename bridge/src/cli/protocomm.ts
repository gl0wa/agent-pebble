import { createCipheriv, createHash, createPublicKey, diffieHellman, generateKeyPairSync, timingSafeEqual } from "node:crypto";
import { isIPv4 } from "node:net";
import { CliError } from "../config.js";

type Fields = Map<number, Buffer | bigint>;

function varint(value: number): Buffer {
  const bytes: number[] = [];
  while (value >= 128) {
    bytes.push((value & 127) | 128);
    value >>>= 7;
  }
  bytes.push(value);
  return Buffer.from(bytes);
}

function bytesField(field: number, bytes: Buffer): Buffer {
  return Buffer.concat([varint(field * 8 + 2), varint(bytes.length), bytes]);
}

function enumField(field: number, value: number): Buffer {
  return value === 0 ? Buffer.alloc(0) : Buffer.concat([varint(field * 8), varint(value)]);
}

function malformed(): never {
  throw new CliError("Invalid provisioning protobuf response");
}

function decode(buffer: Buffer): Fields {
  let offset = 0;
  const readVarint = () => {
    let value = 0n;
    for (let shift = 0n; shift < 64n; shift += 7n) {
      const byte = buffer[offset++];
      if (byte === undefined || (shift === 63n && byte > 1)) malformed();
      value |= BigInt(byte & 127) << shift;
      if (byte < 128) return value;
    }
    return malformed();
  };
  const readBytes = (length: number) => {
    if (length > buffer.length - offset) malformed();
    const value = buffer.subarray(offset, offset + length);
    offset += length;
    return value;
  };
  const fields: Fields = new Map();
  while (offset < buffer.length) {
    const rawTag = readVarint();
    if (rawTag < 8n || rawTag > 0xffffffffn) malformed();
    const tag = Number(rawTag);
    const field = tag >>> 3;
    switch (tag & 7) {
      case 0: fields.set(field, readVarint()); break;
      case 1: readBytes(8); break;
      case 2: fields.set(field, readBytes(Number(readVarint()))); break;
      case 5: readBytes(4); break;
      default: malformed();
    }
  }
  return fields;
}

function enumValue(fields: Fields, field: number): number {
  const value = fields.get(field) ?? 0n;
  if (typeof value !== "bigint" || value > 0xffffffffn) malformed();
  return Number(value);
}

function requiredBytes(fields: Fields, field: number): Buffer {
  const value = fields.get(field);
  if (!Buffer.isBuffer(value)) malformed();
  return value;
}

// SessionData and Sec1Payload from ESP-IDF's session.proto and sec1.proto.
function sessionCommand(type: 0 | 2, body: Buffer): Buffer {
  const payload = Buffer.concat([enumField(1, type), bytesField(20 + type, body)]);
  return Buffer.concat([enumField(2, 1), bytesField(11, payload)]);
}

function sessionResponse(data: Buffer, type: 1 | 3): Fields {
  const session = decode(data);
  if (enumValue(session, 2) !== 1) throw new CliError("Device did not negotiate Security 1");
  const payload = decode(requiredBytes(session, 11));
  if (enumValue(payload, 1) !== type) malformed();
  const fields = decode(requiredBytes(payload, 20 + type));
  if (enumValue(fields, 1) !== 0) throw new CliError("Device rejected the Security 1 handshake");
  return fields;
}

export async function establishSecurity1(
  exchange: (data: Buffer) => Promise<Buffer>, pin: string,
  privateKey = generateKeyPairSync("x25519").privateKey,
): Promise<(data: Buffer) => Buffer> {
  const clientKey = createPublicKey(privateKey).export({ format: "der", type: "spki" }).subarray(-32);
  const challenge = sessionResponse(await exchange(sessionCommand(0, bytesField(1, clientKey))), 1);
  const deviceKey = requiredBytes(challenge, 2);
  const iv = requiredBytes(challenge, 3);
  if (deviceKey.length !== 32 || iv.length !== 16) malformed();
  const publicKey = createPublicKey({
    key: { kty: "OKP", crv: "X25519", x: deviceKey.toString("base64url") }, format: "jwk",
  });
  const shared = diffieHellman({ privateKey, publicKey });
  const proof = createHash("sha256").update(pin).digest();
  for (const [index, byte] of proof.entries()) shared[index] = byte ^ shared[index]!;

  // Espressif uses one continuous CTR stream for both directions and all endpoints.
  const cipher = createCipheriv("aes-256-ctr", shared, iv);
  const verify = bytesField(2, cipher.update(deviceKey));
  const reply = sessionResponse(await exchange(sessionCommand(2, verify)), 3);
  const deviceProof = requiredBytes(reply, 3);
  if (deviceProof.length !== 32 || !timingSafeEqual(cipher.update(deviceProof), clientKey)) {
    throw new CliError("Device failed the Security 1 proof verification");
  }
  return (data) => cipher.update(data);
}

// Wi-Fi fields in network_provisioning's network_config.proto (also used by wifi_config.proto).
type WifiCommand = 0 | 2 | 4;

export function wifiCommand(type: WifiCommand, ssid = "", password = ""): Buffer {
  const fields = type === 2 ? [bytesField(1, Buffer.from(ssid))] : [];
  if (type === 2 && password) fields.push(bytesField(2, Buffer.from(password)));
  return Buffer.concat([enumField(1, type), bytesField(10 + type, Buffer.concat(fields))]);
}

export function wifiResponse(type: WifiCommand, data: Buffer): { connected: boolean; host?: string } {
  const payload = decode(data);
  if (enumValue(payload, 1) !== type + 1) malformed();
  const fields = decode(requiredBytes(payload, 11 + type));
  if (enumValue(fields, 1) !== 0) {
    const action = { 0: "report Wi-Fi status", 2: "set Wi-Fi credentials", 4: "apply Wi-Fi credentials" }[type];
    throw new CliError(`Device could not ${action}`);
  }
  if (type !== 0) return { connected: false };
  switch (enumValue(fields, 2)) {
    case 0: {
      const connection = decode(requiredBytes(fields, 11));
      const address = connection.get(1)?.toString() ?? "";
      return { connected: true, host: isIPv4(address) && address !== "0.0.0.0" ? address : undefined };
    }
    case 1: return { connected: false };
    case 2: throw new CliError("Device disconnected from Wi-Fi");
    case 3: {
      const reason = enumValue(fields, 10);
      throw new CliError(reason === 1 ? "Device could not find the Wi-Fi network"
        : reason === 0 ? "Device could not authenticate to Wi-Fi" : "Device could not connect to Wi-Fi");
    }
    default: return malformed();
  }
}
