import { execFile } from "node:child_process";
import { parseArgs } from "node:util";
import { CliError, prepareConfig } from "../config.js";
import { DeviceRegistry } from "../device/registry.js";
import { settingsAPI } from "../ui/api.js";
import { auditUI } from "../ui/audit.js";
import { startUI, UI_PORT } from "../ui/server.js";
import { onSignals } from "./run.js";

export async function uiCommand(dir: string, args: string[]): Promise<void> {
  const { values } = parseArgs({ args, options: { port: { type: "string" }, "print-url": { type: "boolean" } } });
  const port = values.port === undefined ? UI_PORT : Number(values.port);
  if (values.port !== undefined && (!/^\d+$/u.test(values.port) || port < 1)) {
    throw new CliError("Invalid settings port");
  }
  prepareConfig(dir);
  const stop = new AbortController();
  const removeSignals = onSignals(stop);
  try {
    const ui = await startUI({ port, route: settingsAPI(dir, new DeviceRegistry(dir)),
      onExchange: () => auditUI(dir, "session.exchange", "ok") });
    try {
      if (values["print-url"]) process.stdout.write(ui.url + "\n");
      else {
        process.stdout.write("Local settings are open until this command exits.\n");
        execFile(process.platform === "darwin" ? "open" : "xdg-open", [ui.url], (error) => {
          if (!error || stop.signal.aborted) return;
          process.stderr.write("Could not open a browser. Restart with pebble ui --print-url.\n");
          process.exitCode = 1;
          stop.abort();
        });
      }
      if (!stop.signal.aborted) await new Promise<void>((resolve) => stop.signal.addEventListener("abort", () => resolve(), { once: true }));
    } finally {
      await ui.close();
    }
  } finally {
    removeSignals();
  }
}
