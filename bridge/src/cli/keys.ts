import { createPrivateKey, generateKeyPair } from "node:crypto";
import { join } from "node:path";
import { promisify } from "node:util";
import { CliError, prepareConfig, readPrivateFile, writePrivateFile } from "../config.js";
import { record } from "../core/protocol.js";

export function signingKeyPath(dir: string): string {
  return join(dir, "signing", "dev-rsa3072.pem");
}

function checkKey(path: string): boolean {
  try {
    const key = createPrivateKey(readPrivateFile(path, 8192));
    if (key.asymmetricKeyType !== "rsa" || key.asymmetricKeyDetails?.modulusLength !== 3072 ||
        key.asymmetricKeyDetails.publicExponent !== 65537n) throw new Error();
    return true;
  } catch (error) {
    if (record(error).code === "ENOENT") return false;
    throw new CliError("The signing key must be an RSA-3072 PEM owned by the current user with mode 0600");
  }
}

export async function initSigningKey(dir: string): Promise<string> {
  const path = signingKeyPath(dir);
  prepareConfig(dir);
  prepareConfig(join(dir, "signing"));
  if (checkKey(path)) return path;
  const { privateKey } = await promisify(generateKeyPair)("rsa", {
    modulusLength: 3072, publicExponent: 65537,
    privateKeyEncoding: { type: "pkcs1", format: "pem" },
    publicKeyEncoding: { type: "spki", format: "pem" },
  });
  try {
    writePrivateFile(path, privateKey, false);
  } catch (error) {
    if (record(error).code !== "EEXIST" || !checkKey(path)) throw error;
  }
  return path;
}
