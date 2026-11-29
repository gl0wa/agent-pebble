import { parseArgs } from "node:util";
import type { OrchestratorAdapter } from "../adapters/adapter.js";
import { ReplayAdapter } from "../adapters/replay.js";
import { T3Adapter } from "../adapters/t3/index.js";
import { DEVICE_PORT, record } from "../core/protocol.js";
import { StateStore } from "../core/state.js";
import { BridgeUnavailable, LocalControl, controlRequest } from "../device/control.js";
import { DEVICE_ID, DeviceRegistry } from "../device/registry.js";
import { DeviceServer } from "../device/server.js";
import { CliError, configDir, readT3Token } from "../config.js";
import { ota } from "./ota.js";
import { provision } from "./provision.js";
import { t3Login } from "./t3-login.js";

const usage = `Usage
  pebble run [--t3-url <url> | --mock <fixture.jsonl> [--loop]]
             [--listen <host>] [--port <number>] [--no-mdns]
  pebble t3-login
  pebble devices
  pebble provision --port <tty> [--ssid <ssid>] [--wifi-pass-file <path>]
                   [--bridge auto|host:port]
  pebble ota <device-or-host> [--bin <path>]
  pebble logs <device>
  pebble state`;

function warn(message: string): void {
  process.stderr.write(message + "\n");
}

function print(value: unknown): void {
  process.stdout.write(JSON.stringify(value, null, 2) + "\n");
}

function onSignals(controller: AbortController): () => void {
  const stop = () => controller.abort();
  process.once("SIGINT", stop);
  process.once("SIGTERM", stop);
  return () => {
    process.off("SIGINT", stop);
    process.off("SIGTERM", stop);
  };
}

async function run(dir: string, registry: DeviceRegistry, args: string[]): Promise<void> {
  const { values } = parseArgs({ args, options: {
    mock: { type: "string" }, loop: { type: "boolean" }, "t3-url": { type: "string" },
    listen: { type: "string" }, port: { type: "string" }, "no-mdns": { type: "boolean" },
  } });
  if ((values.loop && !values.mock) || (values.mock && values["t3-url"])) {
    throw new CliError("Use --loop with --mock, or run with --t3-url for a T3 environment");
  }
  const port = values.port === undefined ? DEVICE_PORT : Number(values.port);
  if ((values.port !== undefined && !/^\d+$/u.test(values.port)) || !Number.isInteger(port) || port > 65535) {
    throw new CliError("Invalid bridge port");
  }

  const adapters: OrchestratorAdapter[] = values.mock
    ? [new ReplayAdapter(values.mock, values.loop)]
    : [new T3Adapter({ id: "t3", name: "T3 Code", url: values["t3-url"], token: readT3Token, warn })];
  const state = new StateStore();
  const deviceServer = new DeviceServer(registry, state, warn);
  const control = new LocalControl(dir, state, deviceServer);
  const controller = new AbortController();
  const removeSignalHandlers = onSignals(controller);
  const stopped = new Promise<void>((resolve) => controller.signal.addEventListener("abort", () => resolve(), { once: true }));
  let running: Promise<void[]> | undefined;
  try {
    await control.start();
    const boundPort = await deviceServer.start({ host: values.listen, port, advertise: !values["no-mdns"] });
    process.stdout.write(`AgentPebble bridge listening on port ${boundPort}\n`);
    running = Promise.all(adapters.map((adapter) => adapter.run(
      (event) => deviceServer.publish(state.apply(adapter.id, event)),
      controller.signal,
    )));
    await Promise.race([stopped, running.then(() => stopped)]);
  } finally {
    controller.abort();
    await Promise.allSettled([control.close(), deviceServer.close(), running]);
    removeSignalHandlers();
  }
}

async function main([command, ...args]: string[]): Promise<void> {
  if (!command || command === "--help" || command === "-h" || args.includes("--help")) {
    process.stdout.write(usage + "\n");
    return;
  }
  const dir = configDir();
  const registry = new DeviceRegistry(dir);
  switch (command) {
    case "run":
      await run(dir, registry, args);
      return;
    case "t3-login":
      parseArgs({ args });
      await t3Login();
      process.stdout.write("Saved a 30-day read-only T3 session.\n");
      return;
    case "state":
    case "devices":
      parseArgs({ args });
      try {
        for await (const value of controlRequest(dir, { command })) print(value);
      } catch (error) {
        if (command !== "devices" || !(error instanceof BridgeUnavailable)) throw error;
        print([...registry.read()].map(([id, device]) => ({ id, board: device.board, connected: false })));
      }
      return;
    case "provision": {
      const { values } = parseArgs({ args, options: {
        port: { type: "string" }, ssid: { type: "string" },
        "wifi-pass-file": { type: "string" }, bridge: { type: "string" },
      } });
      if (!values.port) throw new CliError("Provisioning requires --port <tty>");
      const id = await provision(registry, {
        port: values.port, ssid: values.ssid, wifiPassFile: values["wifi-pass-file"], bridge: values.bridge,
      });
      process.stdout.write(`Provisioned ${id}.\n`);
      return;
    }
    case "ota": {
      const { values, positionals: [target, ...extra] } = parseArgs({
        args, options: { bin: { type: "string" } }, allowPositionals: true,
      });
      if (!target || extra.length) throw new CliError("OTA requires one device ID or host");
      let displayed = -1;
      await ota({ target, bin: values.bin, dir, registry, progress: (sent, total) => {
        const percent = Math.floor(sent * 100 / total);
        if (percent === displayed || (percent !== 100 && percent - displayed < 5)) return;
        displayed = percent;
        process.stderr.write(`Firmware upload ${percent}% (${sent}/${total} bytes)\n`);
      } });
      process.stdout.write("Device accepted the firmware image and is rebooting.\n");
      return;
    }
    case "logs": {
      const [device, ...extra] = parseArgs({ args, allowPositionals: true }).positionals;
      if (!device || !DEVICE_ID.test(device) || extra.length) throw new CliError("Logs require one registered device ID");
      const controller = new AbortController();
      const removeSignalHandlers = onSignals(controller);
      try {
        for await (const line of controlRequest(dir, { command, device }, controller.signal)) {
          process.stdout.write(JSON.stringify(line) + "\n");
        }
      } finally {
        removeSignalHandlers();
      }
      return;
    }
    default:
      throw new CliError("Unknown command. Run pebble --help.");
  }
}

try {
  await main(process.argv.slice(2));
} catch (error) {
  const code = record(error).code;
  const message = error instanceof CliError ? error.message
    : typeof code === "string" && code.startsWith("ERR_PARSE_ARGS")
      ? "Invalid command arguments. Run pebble --help."
      : code === "EADDRINUSE" ? "Bridge port or control socket is already in use."
      : code === "ENOENT" ? "A required file was not found."
      : error instanceof Error && /^Invalid replay frame at line \d+$|^Replay fixture is empty$/u.test(error.message)
        ? error.message : "AgentPebble command failed.";
  warn(message);
  process.exitCode = 1;
}
