import { randomBytes } from "node:crypto";
import { chmodSync, closeSync, constants, fchmodSync, fstatSync, fsyncSync, linkSync, lstatSync, mkdirSync, openSync, readSync, realpathSync, renameSync, rmSync, writeFileSync, type BigIntStats } from "node:fs";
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
    const fd = openSync(temporary, "wx", 0o600);
    try {
      fchmodSync(fd, 0o600);
      writeFileSync(fd, contents);
      fsyncSync(fd);
    } finally {
      closeSync(fd);
    }
    if (replace) renameSync(temporary, path);
    else linkSync(temporary, path);
  } finally {
    rmSync(temporary, { force: true });
  }
}

export function withPrivateFile<T>(path: string, limit: number, read: (fd: number, stat: BigIntStats) => T): T {
  const fd = openSync(path, constants.O_RDONLY | constants.O_NOFOLLOW | constants.O_NONBLOCK);
  try {
    const stat = fstatSync(fd, { bigint: true });
    if (!stat.isFile() || stat.uid !== BigInt(process.getuid?.() ?? -1) ||
        (stat.mode & 0o7777n) !== 0o600n || stat.size > limit) {
      throw new CliError("Expected a private 0600 file owned by the current user");
    }
    return read(fd, stat);
  } finally {
    closeSync(fd);
  }
}

export function readPrivateContents(fd: number, size: number): string {
  const bytes = Buffer.alloc(size + 1);
  let length = 0;
  while (length < bytes.length) {
    const count = readSync(fd, bytes, length, bytes.length - length, null);
    if (!count) break;
    length += count;
  }
  if (length !== size) throw new CliError("Private file changed while reading");
  return bytes.toString("utf8", 0, length);
}

export function readPrivateFile(path: string, limit: number): string {
  return withPrivateFile(path, limit, (fd, stat) => readPrivateContents(fd, Number(stat.size)));
}

export async function readPrivateTokenFile(path: string): Promise<string> {
  try {
    return readPrivateFile(path, 8192).trim();
  } catch {
    throw new CliError("T3 token file is missing, invalid or accessible to other users");
  }
}
