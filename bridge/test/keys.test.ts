import { createPrivateKey } from "node:crypto";
import { chmod, mkdtemp, readFile, rm, stat } from "node:fs/promises";
import { expect, it } from "vitest";
import { initSigningKey, signingKeyPath } from "../src/cli/keys.js";

it("creates a private ESP signing key and preserves it across repeated initialization", async () => {
  const dir = await mkdtemp("/tmp/pebble-signing-");
  try {
    const path = signingKeyPath(dir);
    await expect(initSigningKey(dir)).resolves.toBe(path);
    const before = await readFile(path);
    expect((await stat(path)).mode & 0o777).toBe(0o600);
    expect(createPrivateKey(before)).toMatchObject({
      asymmetricKeyType: "rsa", asymmetricKeyDetails: { modulusLength: 3072, publicExponent: 65537n },
    });
    await expect(initSigningKey(dir)).resolves.toBe(path);
    expect(await readFile(path)).toEqual(before);
    await chmod(path, 0o640);
    await expect(initSigningKey(dir)).rejects.toThrow("mode 0600");
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
});
