import { execFile } from "node:child_process";
import { accessSync, constants } from "node:fs";
import { homedir } from "node:os";
import { join, resolve } from "node:path";
import { promisify } from "node:util";
import { CliError, configDir, prepareConfig, t3TokenPath, writePrivateFile } from "../config.js";

interface Invocation {
  executable: string;
  args: string[];
  env?: NodeJS.ProcessEnv;
}

function executable(path: string): boolean {
  try {
    accessSync(path, constants.X_OK);
    return true;
  } catch {
    return false;
  }
}

function findT3(): Invocation {
  const shim = join(homedir(), ".t3/bin/t3");
  if (executable(shim)) return { executable: shim, args: [] };

  for (const directory of (process.env.PATH ?? "").split(":").filter(Boolean)) {
    const path = join(directory, "t3");
    if (executable(path)) return { executable: path, args: [] };
  }

  const app = "/Applications/T3 Code (Beta).app/Contents";
  const electron = join(app, "MacOS/T3 Code (Beta)");
  if (executable(electron)) {
    return {
      executable: electron,
      args: [join(app, "Resources/app.asar/apps/server/dist/bin.mjs")],
      env: { ...process.env, ELECTRON_RUN_AS_NODE: "1" },
    };
  }
  throw new CliError("T3 CLI was not found. Open T3 Code to install its CLI shim, or put t3 on PATH.");
}

export async function t3Login(operate = false): Promise<void> {
  const operatePath = join(configDir(), "t3-operate-token");
  const output = operate ? operatePath : t3TokenPath();
  if (!operate && resolve(output) === resolve(operatePath)) {
    throw new CliError("The read-only session requires a separate file from t3-operate-token");
  }
  const invocation = findT3();
  prepareConfig(configDir());
  const scope = operate ? "orchestration:operate" : "orchestration:read";
  const args = ["auth", "session", "issue", "--scope", scope,
    "--label", operate ? "agent-pebble-respond" : "agent-pebble-bridge", "--ttl", "30d", "--token-only"];
  let token: string;
  try {
    const { stdout } = await promisify(execFile)(invocation.executable, [...invocation.args, ...args], {
      env: invocation.env, timeout: 30_000, maxBuffer: 8192,
    });
    token = stdout.trim();
    if (!/^[A-Za-z0-9._~+/=-]+$/u.test(token)) throw new Error();
  } catch {
    throw new CliError("T3 did not issue the requested session. Check that the T3 CLI is installed and uses the expected profile.");
  }
  writePrivateFile(output, token + "\n");
}
