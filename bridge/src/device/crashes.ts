import { execFileSync } from "node:child_process";
import { constants, accessSync, readdirSync, rmSync, statSync } from "node:fs";
import { homedir } from "node:os";
import { delimiter, join } from "node:path";
import { CliError, prepareConfig, readPrivateFile, writePrivateFile } from "../config.js";
import { array, integer, nowSeconds, record, string } from "../core/protocol.js";
import { DEVICE_ID } from "./registry.js";

const ADDRESS = /^0x[\da-f]{1,8}$/iu;
const REASON = /^[a-zA-Z0-9_-]{1,24}$/u;
const VERSION = /^[a-zA-Z0-9_.+-]{1,24}$/u;
const FILENAME = /^([a-f0-9]{32}|pebble-[a-f0-9]{4})-(\d+)\.json$/u;
const CRASH_BYTES = 4096;
const CRASH_PER_DEVICE = 8;
const CRASH_TOTAL = 64;

function address(value: unknown): string | undefined {
  return typeof value === "string" && ADDRESS.test(value) ? value : undefined;
}

export function storeCrash(dir: string, device: string, frame: Record<string, unknown>): void {
  const reason = string(frame.reason);
  if (!DEVICE_ID.test(device) || !REASON.test(reason)) return;
  const reported = integer(frame.at);
  const at = reported && reported <= 253402300799 ? reported : nowSeconds();
  const fw = string(frame.fw);
  const task = string(frame.task);
  const contents = JSON.stringify({
    t: "crash", device, at, reason, fw: VERSION.test(fw) ? fw : undefined,
    pc: address(frame.pc), bt: array(frame.bt).slice(0, 32).flatMap((value) => address(value) ?? []),
    task: REASON.test(task) ? task : undefined, core: integer(frame.core), nested: integer(frame.nested),
    nested_pc: address(frame.nested_pc),
  }, null, 2) + "\n";
  const crashes = join(dir, "crashes");
  prepareConfig(crashes);
  for (let offset = 0; offset < 60; offset++) {
    const path = join(crashes, `${device}-${at + offset}.json`);
    try {
      writePrivateFile(path, contents, false);
      pruneCrashes(crashes, device);
      return;
    } catch (error) {
      if (record(error).code !== "EEXIST") throw error;
      if (readPrivateFile(path, CRASH_BYTES) === contents) return;
    }
  }
  throw new CliError("Too many crash reports share the same device and time");
}

function list(path: string): string[] {
  try { return readdirSync(path); } catch (error) {
    if (record(error).code === "ENOENT") return [];
    throw error;
  }
}

function crashFiles(dir: string) {
  return list(dir).flatMap((name) => {
    const match = FILENAME.exec(name);
    return match ? [{ name, device: match[1], timestamp: Number(match[2]) }] : [];
  });
}

function pruneCrashes(dir: string, device: string): void {
  const byArrival = crashFiles(dir).map((entry) => {
    const path = join(dir, entry.name);
    return { ...entry, path, time: statSync(path).mtimeMs };
  }).sort((a, b) => b.time - a.time || b.timestamp - a.timestamp);
  const excess = new Set([
    ...byArrival.filter((entry) => entry.device === device).slice(CRASH_PER_DEVICE),
    ...byArrival.slice(CRASH_TOTAL),
  ]);
  for (const { path } of excess) rmSync(path, { force: true });
}

function decoder(): string {
  const tool = "xtensa-esp32s3-elf-addr2line";
  const roots = [process.env.IDF_TOOLS_PATH || join(homedir(), ".espressif"), join(homedir(), ".espressif")];
  const fromIdf = roots.flatMap((root) => ["xtensa-esp-elf", "xtensa-esp32s3-elf"].flatMap((name) => {
    const versions = join(root, "tools", name);
    return list(versions).sort().reverse().map(
      (version) => join(versions, version, name, "bin"),
    );
  }));
  for (const dir of [...(process.env.PATH ?? "").split(delimiter).filter(Boolean), ...fromIdf]) {
    const path = join(dir, tool);
    try {
      accessSync(path, constants.X_OK);
      return path;
    } catch {
      // Try the next toolchain directory.
    }
  }
  throw new CliError("Could not find xtensa-esp32s3-elf-addr2line. Activate the ESP-IDF toolchain and retry.");
}

export function readCrashes(dir: string, elf?: string): unknown[] {
  const crashes = join(dir, "crashes");
  const names = crashFiles(crashes).sort((a, b) => b.timestamp - a.timestamp || a.name.localeCompare(b.name));
  if (elf !== undefined) {
    try { accessSync(elf, constants.R_OK); } catch { throw new CliError("Could not read the supplied ELF"); }
  }
  let tool: string | undefined;
  return names.map(({ name }) => {
    const crash = record(JSON.parse(readPrivateFile(join(crashes, name), CRASH_BYTES)));
    if (!elf) return crash;
    const addresses = [...new Set([crash.pc, ...array(crash.bt), crash.nested_pc].flatMap((value) => address(value) ?? []))];
    if (!addresses.length) return crash;
    tool ??= decoder();
    try {
      const decoded = execFileSync(tool, ["-a", "-f", "-i", "-p", "-s", "-e", elf, ...addresses], {
        encoding: "utf8", timeout: 5000, maxBuffer: 64 * 1024, stdio: ["ignore", "pipe", "pipe"],
      }).trim();
      return { ...crash, decoded };
    } catch {
      throw new CliError("ESP-IDF addr2line could not decode a crash report with the supplied ELF");
    }
  });
}
