import { randomBytes } from "node:crypto";
import { chmodSync, linkSync, lstatSync, mkdirSync, realpathSync, renameSync, rmSync, writeFileSync } from "node:fs";
import { open } from "node:fs/promises";
import { homedir } from "node:os";
import { dirname, isAbsolute, join } from "node:path";

export class CliError extends Error {}

export function configDir(): string {
  return join(process.env.XDG_CONFIG_HOME || join(homedir(), ".config"), "agentpebble");
}

export function t3TokenPath(): string {
  return process.env.PEBBLE_T3_TOKEN_FILE || join(configDir(), "t3-token");
}

export function prepareConfig(dir: string): void {
  mkdirSync(dir, { recursive: true, mode: 0o700 });
  const stat = lstatSync(dir);
  if (!stat.isDirectory() || stat.uid !== process.getuid?.()) {
    throw new CliError("The AgentPebble config directory must be owned by the current user");
  }
  if ((stat.mode & 0o777) !== 0o700) chmodSync(dir, 0o700);
}

// Prefer a stable PATH entry so package-manager upgrades do not invalidate installed commands.
export function stableNodePath(): string {
  const real = realpathSync(process.execPath);
  for (const directory of (process.env.PATH ?? "").split(":").filter(Boolean)) {
    const candidate = join(directory, "node");
    try {
      if (isAbsolute(candidate) && !candidate.includes("/.") && realpathSync(candidate) === real) return candidate;
    } catch {
      // No matching executable at this PATH entry.
    }
  }
  return real;
}

export function writePrivateFile(path: string, contents: string, replace = true): void {
  const temporary = join(dirname(path), `.pebble-${randomBytes(12).toString("hex")}.tmp`);
  try {
    writeFileSync(temporary, contents, { mode: 0o600, flag: "wx" });
    if (replace) renameSync(temporary, path);
    else linkSync(temporary, path);
  } finally {
    rmSync(temporary, { force: true });
  }
}

export async function readT3Token(path = t3TokenPath()): Promise<string> {
  try {
    const file = await open(path, "r");
    try {
      const stat = await file.stat();
      if (!stat.isFile() || stat.uid !== process.getuid?.() || (stat.mode & 0o077) !== 0 || stat.size > 8192) {
        throw new Error();
      }
      const token = (await file.readFile("utf8")).trim();
      if (!/^[A-Za-z0-9._~+/=-]+$/u.test(token)) throw new Error();
      return token;
    } finally {
      await file.close();
    }
  } catch {
    throw new CliError("T3 token file is missing, invalid or accessible to other users");
  }
}
