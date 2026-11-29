import { closeSync, constants, fstatSync, openSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { CliError } from "../config.js";

export function auditUI(dir: string, action: string, outcome: "started" | "ok" | "failed"): void {
  const fd = openSync(join(dir, "ui-audit.jsonl"),
    constants.O_WRONLY | constants.O_APPEND | constants.O_CREAT | constants.O_NOFOLLOW | constants.O_NONBLOCK, 0o600);
  try {
    const stat = fstatSync(fd);
    if (!stat.isFile() || stat.uid !== process.getuid?.() || (stat.mode & 0o7777) !== 0o600) {
      throw new CliError("The settings audit log must be a private file");
    }
    writeFileSync(fd, JSON.stringify({ at: new Date().toISOString(), action, outcome }) + "\n");
  } finally {
    closeSync(fd);
  }
}
