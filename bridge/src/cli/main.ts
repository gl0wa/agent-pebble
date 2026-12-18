import { parseArgs } from "node:util";
import { record } from "../core/protocol.js";
import { BridgeUnavailable, controlRequest } from "../device/control.js";
import { DeviceRegistry } from "../device/registry.js";
import { CliError, configDir } from "../config.js";
import { readCrashes } from "../device/crashes.js";
import { adaptersCommand } from "./adapters.js";
import { configCommand, envCommand } from "./config.js";
import { deviceLogs } from "./logs.js";
import { run } from "./run.js";
import { serviceCommand } from "./service.js";
import { enroll } from "./enroll.js";
import { initSigningKey, signingKeyPath } from "./keys.js";
import { deviceManagement, ota } from "./ota.js";
import { provision, wifiProfile } from "./provision.js";
import { t3Login } from "./t3-login.js";
import { uiCommand } from "./ui.js";
import { voiceCommand } from "./voice.js";

const usage = `Usage
  pebble run [--t3-url <url> | --mock <fixture.jsonl> [--loop]]
             [--listen <host>] [--port <number>] [--no-mdns]
             [--gateway-listen tailscale|private-ip|127.0.0.1]
             [--legacy-v1 --legacy-device <pebble-xxxx> ...]
  pebble gateway (--tailscale <peer> | --wireguard <private-ip> | --ssh)
                 [--listen <ipv4>] [--port <number>] [--public]
  pebble t3-login [--operate]
  pebble voice setup | test <wav> [--mode <mode>] [--focused [--free-text]]
  pebble ui [--port <number>] [--print-url]
  pebble config get [key] | set <key> <value> | path
  pebble env add <id> --url <url> [--token-file <path>] | remove <id> | list
  pebble env pair <id> --url <url> [--scope read|operate] [--name <name>] [--code-file <path>]
  pebble env import-linked [--operate]
  pebble service install|uninstall|status|logs [--dry-run] [--gateway-listen <address>] (install only)
  pebble adapters install|uninstall claude|codex [--dry-run]
  pebble hook claude|codex|muse
  pebble devices [grant|revoke <device-id> voice|respond]
  pebble devices rename <device-id> <label> | revoke <device-id>
  pebble enroll --port <tty> [--bridge auto|host:port|auto+host:port] [--ssid <ssid>] [--wifi-pass-file <path>]
  pebble wifi add|remove --port <tty> --ssid <ssid> [--wifi-pass-file <path>]
  pebble provision --port <tty> [--bridge auto|host:port|auto+host:port] [--ssid <ssid>] [--wifi-pass-file <path>]
  pebble provision --ble --ssid <ssid> [--device <pebble-xxxx>] [--pin-file <path>]
                   [--wifi-pass-file <path>]
  pebble ota <device-or-host> [--bin <path>] [--allow-downgrade | --legacy-v1]
  pebble info <device-or-host>
  pebble reboot <device-or-host>
  pebble keys init|path
  pebble logs <device> [--level <level>] [--tag <tag>] [--since <time>] [--color]
  pebble crashes [--decode --elf <path>]
  pebble brief [on|off]
  pebble state`;

function warn(message: string): void {
  process.stderr.write(message + "\n");
}

function print(value: unknown): void {
  process.stdout.write(JSON.stringify(value, null, 2) + "\n");
}

async function main([command, ...args]: string[]): Promise<void> {
  if (!command || command === "--help" || command === "-h" || args.includes("--help")) {
    process.stdout.write(usage + "\n");
    return;
  }
  if (command === "gateway") return (await import("./gateway.js")).gatewayCommand(args);
  const dir = configDir();
  const registry = new DeviceRegistry(dir);
  switch (command) {
    case "run":
      await run(dir, registry, args, warn);
      return;
    case "t3-login": {
      const { values } = parseArgs({ args, options: { operate: { type: "boolean" } } });
      await t3Login(values.operate);
      process.stdout.write(values.operate ? "Saved a 30-day T3 operate session.\n" : "Saved a 30-day read-only T3 session.\n");
      return;
    }
    case "ui":
      await uiCommand(dir, args);
      return;
    case "config":
      await configCommand(dir, args, print);
      return;
    case "voice":
      await voiceCommand(dir, args, print);
      return;
    case "env":
      await envCommand(dir, args, print);
      return;
    case "service":
      serviceCommand(dir, args);
      return;
    case "adapters":
      adaptersCommand(dir, args);
      return;
    case "hook":
      await (await import("./hook.js")).hookCommand(args);
      return;
    case "crashes": {
      const { values } = parseArgs({ args, options: { decode: { type: "boolean" }, elf: { type: "string" } } });
      if (Boolean(values.decode) !== Boolean(values.elf)) throw new CliError("Use --decode with --elf <path>");
      print(await readCrashes(dir, values.elf));
      return;
    }
    case "brief":
      if (args.length) {
        if (args.length !== 1) throw new CliError("Use pebble brief [on|off]");
        (await import("../core/brief.js")).setBrief(dir, args[0]!);
        print({ enabled: args[0] === "on" });
        return;
      }
    case "state":
    case "devices": {
      if (command === "devices" && args.length) {
        const [action, id, grant, ...extra] = args;
        if (action === "rename" && id && grant && !extra.length) {
          registry.rename(id, grant);
          return;
        }
        if (action === "revoke" && id && grant === undefined) {
          registry.revoke(id);
          return;
        }
        if ((action !== "grant" && action !== "revoke") || !id ||
            (grant !== "voice" && grant !== "respond") || extra.length) {
          throw new CliError("Use pebble devices grant|revoke <id> voice|respond");
        }
        print({ id, grants: await registry.setGrant(id, grant, action === "grant") });
        return;
      }
    }
      parseArgs({ args });
      try {
        for await (const value of controlRequest(dir, { command })) print(value);
      } catch (error) {
        if (command !== "devices" || !(error instanceof BridgeUnavailable)) throw error;
        print([...registry.read()].map(([id, device]) => ({
          id, label: device.label, board: device.board, connected: false, grants: device.grants,
        })));
      }
      return;
    case "enroll": {
      const { values } = parseArgs({ args, options: {
        port: { type: "string" }, bridge: { type: "string" }, ssid: { type: "string" },
        "wifi-pass-file": { type: "string" },
      } });
      if (!values.port) throw new CliError("USB enrollment requires --port <tty>");
      const id = await enroll(registry, {
        port: values.port, bridge: values.bridge, ssid: values.ssid, wifiPassFile: values["wifi-pass-file"],
      });
      process.stdout.write(`Enrolled ${id}.\n`);
      return;
    }
    case "wifi": {
      const [action, ...rest] = args;
      if (action !== "add" && action !== "remove") throw new CliError("Use wifi add or wifi remove");
      const { values } = parseArgs({ args: rest, options: {
        port: { type: "string" }, ssid: { type: "string" }, "wifi-pass-file": { type: "string" },
      } });
      if (!values.port || !values.ssid) throw new CliError("Wi-Fi profiles require --port and --ssid");
      await wifiProfile(action, { port: values.port, ssid: values.ssid, wifiPassFile: values["wifi-pass-file"] });
      process.stdout.write(action === "add" ? "Wi-Fi profile saved.\n" : "Wi-Fi profile removed.\n");
      return;
    }
    case "provision": {
      const { values } = parseArgs({ args, options: {
        port: { type: "string" }, bridge: { type: "string" }, ble: { type: "boolean" }, ssid: { type: "string" },
        device: { type: "string" }, "pin-file": { type: "string" },
        "wifi-pass-file": { type: "string" },
      } });
      const options = { ssid: values.ssid, wifiPassFile: values["wifi-pass-file"] };
      let id: string;
      if (values.ble) {
        if (values.bridge !== undefined) throw new CliError("--bridge requires USB");
        if (values.port !== undefined) throw new CliError("Choose either --ble or --port <tty>");
        const { provisionBle } = await import("./provision-ble.js");
        id = await provisionBle({ ...options, device: values.device, pinFile: values["pin-file"] });
      } else {
        if (values.device !== undefined || values["pin-file"] !== undefined) {
          throw new CliError("--device and --pin-file require --ble");
        }
        if (!values.port) throw new CliError("Provisioning requires --ble or --port <tty>");
        id = await provision({ ...options, port: values.port, bridge: values.bridge });
      }
      process.stdout.write(`Provisioned ${id}.\n`);
      return;
    }
    case "ota": {
      const { values, positionals: [target, ...extra] } = parseArgs({
        args, options: { bin: { type: "string" }, "allow-downgrade": { type: "boolean" },
          "legacy-v1": { type: "boolean" } }, allowPositionals: true,
      });
      if (!target || extra.length) throw new CliError("OTA requires one device ID or host");
      let displayed = -1;
      await ota({ target, bin: values.bin, dir, registry, allowDowngrade: values["allow-downgrade"],
        legacyV1: values["legacy-v1"], progress: (sent, total) => {
        const percent = Math.floor(sent * 100 / total);
        if (percent === displayed || (percent !== 100 && percent - displayed < 5)) return;
        displayed = percent;
        process.stderr.write(`Firmware upload ${percent}% (${sent}/${total} bytes)\n`);
      } });
      process.stdout.write("Device accepted the firmware image and is rebooting.\n");
      return;
    }
    case "info":
    case "reboot": {
      const { positionals: [target, ...extra] } = parseArgs({ args, allowPositionals: true });
      if (!target || extra.length) throw new CliError("Provide one device ID or host");
      print(await deviceManagement({ target, dir, registry }, command === "info" ? "/info" : "/reboot"));
      return;
    }
    case "keys": {
      const [action, ...extra] = args;
      if ((action !== "init" && action !== "path") || extra.length) throw new CliError("Use pebble keys init|path");
      const path = action === "init" ? await initSigningKey(dir) : signingKeyPath(dir);
      process.stdout.write(path + "\n");
      return;
    }
    case "logs":
      await deviceLogs(dir, args);
      return;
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
