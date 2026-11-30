import { execFile } from "node:child_process";
import { redactedSummary } from "../core/redact.js";

export function notifyDeviceAction(message: string): void {
  const text = redactedSummary(message);
  if (process.platform === "darwin") {
    execFile("/usr/bin/osascript", ["-e", "on run argv", "-e",
      'display notification (item 1 of argv) with title "AgentPebble"', "-e", "end run", "--", text], () => {});
  } else if (process.platform === "linux") {
    execFile("notify-send", ["--", "AgentPebble", text], () => {});
  }
}
