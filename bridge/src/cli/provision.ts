import { readFile } from "node:fs/promises";
import { record, string } from "../core/protocol.js";
import { DEVICE_ID } from "../device/registry.js";
import { CliError } from "../config.js";
import { openConsolePort, type ConsolePort } from "./serial.js";

const CONSOLE_TIMEOUT_MS = 2100;

export class DeviceRejected extends CliError {}

function sendCommand(serial: ConsolePort, command: string): Promise<Record<string, unknown>> {
  validateConsoleCommand(command);
  return new Promise((resolve, reject) => {
    let buffered = "";
    const finish = (error?: Error, data?: Record<string, unknown>) => {
      clearTimeout(timer);
      serial.off("data", onData);
      serial.off("error", onError);
      serial.off("close", onClose);
      if (error) reject(error);
      else resolve(data ?? {});
    };
    const onError = () => finish(new CliError("USB console communication failed"));
    const onClose = () => finish(new CliError("USB console closed before replying"));
    const onData = (chunk: Buffer) => {
      buffered += chunk.toString("utf8");
      let newline: number;
      while ((newline = buffered.indexOf("\n")) >= 0) {
        const line = replyStart(buffered.slice(0, newline).trim());
        buffered = buffered.slice(newline + 1);
        if (line.startsWith("PEBBLE_ERR ")) {
          finish(new DeviceRejected("The device rejected the USB command"));
          return;
        }
        if (!line.startsWith("PEBBLE_OK ")) continue;
        try {
          const value: unknown = JSON.parse(line.slice("PEBBLE_OK ".length));
          if (value === null || typeof value !== "object" || Array.isArray(value)) throw new Error();
          finish(undefined, record(value));
        } catch {
          finish(new CliError("The USB console returned an invalid acknowledgement"));
        }
        return;
      }
      if (buffered.length > 8192) buffered = "";
    };
    const timer = setTimeout(() => finish(new CliError("USB console did not reply within two seconds")), CONSOLE_TIMEOUT_MS);
    serial.on("data", onData);
    serial.once("error", onError);
    serial.once("close", onClose);
    serial.write(command, (error) => { if (error) onError(); });
  });
}

/**
 * Older firmware can append a reply to a partial log line. Only a success reply (whose JSON is then
 * validated) is taken from mid-line; errors must start the line so log text cannot fake one.
 */
export function replyStart(line: string): string {
  const at = line.indexOf("PEBBLE_OK ");
  return at > 0 && !line.startsWith("PEBBLE_ERR ") ? line.slice(at) : line;
}

export function checkBridgeAddress(address: string): string {
  if (address === "auto") return address;
  if (Buffer.byteLength(address) > 63 || !/^(?:auto\+)?(?:[a-z0-9.-]+|\[[a-f0-9:]+\]):\d{1,5}$/iu.test(address)) {
    throw new CliError("Use auto, host:port or auto+host:port (63 bytes maximum) for --bridge");
  }
  const port = Number(address.slice(address.lastIndexOf(":") + 1));
  if (port < 1 || port > 65535) throw new CliError("Bridge port must be between 1 and 65535");
  return address;
}

export async function readWifiPassword(file?: string): Promise<string | undefined> {
  if (file === undefined) return process.env.PEBBLE_WIFI_PASS;
  try {
    return (await readFile(file, "utf8")).replace(/\r?\n$/u, "");
  } catch {
    throw new CliError("Could not read the Wi-Fi password file");
  }
}

export async function withConsole<T>(port: string, action: (send: ConsoleCommand) => Promise<T>): Promise<T> {
  const { serial, close } = await openConsolePort(port);
  // The port can report errors asynchronously between commands.
  serial.on("error", () => {});
  try {
    return await action((command) => sendCommand(serial, command));
  } finally {
    await close();
  }
}

type ConsoleCommand = (command: string) => Promise<Record<string, unknown>>;

export function validateConsoleCommand(command: string): void {
  if (Buffer.byteLength(command) > 512) throw new CliError("Command exceeds the 512-byte USB console limit");
}

export interface WifiOptions { ssid?: string; wifiPassFile?: string }

function validateSsid(wifi_ssid?: string) {
  if (wifi_ssid !== undefined && (!wifi_ssid || Buffer.byteLength(wifi_ssid) > 32 || wifi_ssid.includes("\0"))) {
    throw new CliError("The Wi-Fi SSID must have 1 to 32 UTF-8 bytes");
  }
}

export async function wifiFields(options: WifiOptions) {
  const wifi_ssid = options.ssid;
  validateSsid(wifi_ssid);
  const wifi_pass = await readWifiPassword(options.wifiPassFile);
  if (wifi_pass !== undefined && (Buffer.byteLength(wifi_pass) > 63 || wifi_pass.includes("\0"))) {
    throw new CliError("The Wi-Fi password must be at most 63 UTF-8 bytes");
  }
  return { wifi_ssid, wifi_pass };
}

export async function provision(options: WifiOptions & { port: string; bridge?: string }): Promise<string> {
  const bridge = options.bridge === undefined ? undefined : checkBridgeAddress(options.bridge);
  // A route-only change must never pick up an unrelated password from the shell.
  const wifi = bridge && options.ssid === undefined && options.wifiPassFile === undefined
    ? { wifi_ssid: undefined, wifi_pass: undefined } : await wifiFields(options);
  if (!bridge && wifi.wifi_ssid === undefined && wifi.wifi_pass === undefined) {
    throw new CliError("Provide Wi-Fi settings to provision over USB");
  }
  return withConsole(options.port, async (send) => {
    const info = await send("pebble.info\n");
    const id = string(info.device_id, string(info.device));
    if (!DEVICE_ID.test(id)) throw new CliError("USB console reported an invalid device ID");
    await send(`pebble.provision ${JSON.stringify({ ...wifi, bridge })}\n`);
    return id;
  });
}

export async function wifiProfile(action: "add" | "remove", options: WifiOptions & { port: string; ssid: string }) {
  validateSsid(options.ssid);
  if (action === "remove" && options.wifiPassFile !== undefined) {
    throw new CliError("Remove only needs --port and --ssid");
  }
  const fields = action === "add" ? await wifiFields(options) : { wifi_ssid: options.ssid };
  if (action === "add" && !("wifi_pass" in fields && typeof fields.wifi_pass === "string")) {
    throw new CliError("Set PEBBLE_WIFI_PASS or use --wifi-pass-file (empty file for an open network)");
  }
  await withConsole(options.port, async (send) => {
    const info = await send("pebble.info\n");
    if (!DEVICE_ID.test(string(info.device_id, string(info.device)))) throw new CliError("Invalid USB device ID");
    await send(`pebble.wifi ${JSON.stringify({ action, ...fields })}\n`);
  });
}
