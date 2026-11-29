import { execFileSync, spawnSync } from "node:child_process";
import { existsSync, mkdirSync, realpathSync, rmSync } from "node:fs";
import { homedir } from "node:os";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";
import { parseArgs } from "node:util";
import { CliError, prepareConfig, writePrivateFile } from "../config.js";

const LABEL = "dev.agentpebble.bridge";
const UNIT = LABEL + ".service";

function xml(value: string): string {
  return value.replace(/&/gu, "&amp;").replace(/</gu, "&lt;").replace(/>/gu, "&gt;");
}

function systemdValue(value: string): string {
  return '"' + value.replace(/[\\"\n\r\t%]/gu, (char) => ({
    "\\": "\\\\", '"': '\\"', "\n": "\\n", "\r": "\\r", "\t": "\\t", "%": "%%",
  })[char] ?? char) + '"';
}

function unitFile(mac: boolean, node: string, script: string, environment: [string, string][], log: string): string {
  if (!mac) {
    return [
      "[Unit]",
      "Description=AgentPebble bridge",
      "After=network-online.target",
      "",
      "[Service]",
      `ExecStart=:${systemdValue(node)} ${systemdValue(script)} run`,
      ...environment.map(([key, value]) => `Environment=${systemdValue(`${key}=${value}`)}`),
      "Restart=always",
      "RestartSec=5",
      "",
      "[Install]",
      "WantedBy=default.target",
      "",
    ].join("\n");
  }
  const env = environment.map(([key, value]) => `    <key>${key}</key><string>${xml(value)}</string>`).join("\n");
  return `<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>Label</key><string>${LABEL}</string>
  <key>ProgramArguments</key>
  <array>
    <string>${xml(node)}</string>
    <string>${xml(script)}</string>
    <string>run</string>
  </array>
  ${environment.length ? `<key>EnvironmentVariables</key>
  <dict>
${env}
  </dict>` : ""}
  <key>RunAtLoad</key><true/>
  <key>KeepAlive</key><true/>
  <key>StandardOutPath</key><string>${xml(join(log, "bridge.log"))}</string>
  <key>StandardErrorPath</key><string>${xml(join(log, "bridge-error.log"))}</string>
</dict>
</plist>
`;
}

function invoke(executable: string, args: string[], output = false): void {
  try {
    execFileSync(executable, args, { stdio: output ? "inherit" : ["ignore", "ignore", "ignore"] });
  } catch {
    throw new CliError(`${executable} could not complete the service command`);
  }
}

// Prefer a stable PATH entry (e.g. /opt/homebrew/bin/node) that resolves to the running node, so the
// service survives package-manager upgrades that replace versioned install directories.
function stableNodePath(): string {
  const real = realpathSync(process.execPath);
  for (const directory of (process.env.PATH ?? "").split(":").filter(Boolean)) {
    const candidate = join(directory, "node");
    try {
      if (!candidate.includes("/.") && realpathSync(candidate) === real) return candidate;
    } catch {
      // not present in this PATH entry
    }
  }
  return real;
}

export function serviceCommand(dir: string, [command, ...args]: string[]): void {
  const { values } = parseArgs({ args, options: { "dry-run": { type: "boolean" } } });
  if (!command || !["install", "uninstall", "status", "logs"].includes(command)) {
    throw new CliError("Use pebble service install|uninstall|status|logs [--dry-run]");
  }
  const mac = process.platform === "darwin";
  if (!mac && process.platform !== "linux") throw new CliError("Service management requires macOS or Linux");
  const log = join(homedir(), "Library/Logs/AgentPebble");
  const target = mac ? join(homedir(), "Library/LaunchAgents", LABEL + ".plist")
    : join(dirname(dir), "systemd/user", UNIT);
  const domain = `gui/${process.getuid?.()}`;
  const label = `${domain}/${LABEL}`;

  if (command === "install" || values["dry-run"]) {
    const node = stableNodePath();
    const entrypoint = fileURLToPath(new URL("../../dist/cli/main.js", import.meta.url));
    const script = existsSync(entrypoint) ? realpathSync(entrypoint) : entrypoint;
    const environment: [string, string][] = Object.entries({
      XDG_CONFIG_HOME: dirname(dir),
      PEBBLE_T3_TOKEN_FILE: process.env.PEBBLE_T3_TOKEN_FILE,
    }).flatMap(([key, value]) => value ? [[key, value]] : []);
    const contents = unitFile(mac, node, script, environment, log);
    if (values["dry-run"]) {
      process.stdout.write(contents);
      return;
    }
    if (!existsSync(script)) throw new CliError("Run npm run build in bridge/ before installing the service");
    mkdirSync(dirname(target), { recursive: true });
    if (mac) {
      prepareConfig(log);
      if (spawnSync("launchctl", ["print", label], { stdio: "ignore" }).status === 0) invoke("launchctl", ["bootout", label]);
      writePrivateFile(target, contents);
      invoke("launchctl", ["bootstrap", domain, target]);
    } else {
      writePrivateFile(target, contents);
      invoke("systemctl", ["--user", "daemon-reload"]);
      invoke("systemctl", ["--user", "enable", UNIT]);
      invoke("systemctl", ["--user", "restart", UNIT]);
    }
  } else if (command === "uninstall") {
    if (mac) {
      if (spawnSync("launchctl", ["print", label], { stdio: "ignore" }).status === 0) invoke("launchctl", ["bootout", label]);
      rmSync(target, { force: true });
    } else if (existsSync(target)) {
      invoke("systemctl", ["--user", "disable", "--now", UNIT]);
      rmSync(target, { force: true });
      invoke("systemctl", ["--user", "daemon-reload"]);
    }
  } else if (command === "status") {
    if (mac) invoke("launchctl", ["print", label], true);
    else invoke("systemctl", ["--user", "status", UNIT, "--no-pager"], true);
  } else if (mac) {
    const files = ["bridge.log", "bridge-error.log"].map((name) => join(log, name)).filter(existsSync);
    if (files.length) invoke("tail", ["-n", "100", ...files], true);
    else process.stdout.write("No service logs yet.\n");
  } else invoke("journalctl", ["--user", "--unit", UNIT, "-n", "100", "--no-pager"], true);
}
