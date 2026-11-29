import { readFile } from "node:fs/promises";
import { isIP } from "node:net";
import { truncate } from "../core/limits.js";
import { record, string } from "../core/protocol.js";
import { DEVICE_ID, DeviceRegistry } from "../device/registry.js";
import { CliError } from "../config.js";
import type { SerialPort } from "serialport";

const CONSOLE_TIMEOUT_MS = 2100;

class DeviceRejected extends CliError {}

function sendCommand(serial: SerialPort, command: string): Promise<Record<string, unknown>> {
  if (Buffer.byteLength(command) > 512) throw new CliError("Provisioning command exceeds the 512-byte USB limit");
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
        const line = buffered.slice(0, newline).trim();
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

export function checkBridgeAddress(address: string): string {
  if (address === "auto") return address;
  if (!/^(?:[a-z0-9.-]+|\[[a-f0-9:]+\]):\d{1,5}$/iu.test(address)) {
    throw new CliError("Use auto or a host:port for --bridge");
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

export async function provision(registry: DeviceRegistry, options: {
  port: string; ssid?: string; wifiPassFile?: string; bridge?: string;
}): Promise<string> {
  const bridge = options.bridge === undefined ? undefined : checkBridgeAddress(options.bridge);
  const wifiPass = await readWifiPassword(options.wifiPassFile || undefined);
  const { SerialPort } = await import("serialport");
  return registry.provisioning(async (devices, save) => {
    const serial = new SerialPort({ path: options.port, baudRate: 115200, autoOpen: false });
    // The port can report errors asynchronously between commands.
    serial.on("error", () => {});
    await new Promise<void>((resolve, reject) => {
      serial.open((error) => error ? reject(new CliError("Could not open the USB console")) : resolve());
    });
    try {
      const info = await sendCommand(serial, "pebble.info\n");
      const id = string(info.device);
      if (!DEVICE_ID.test(id)) throw new CliError("USB console reported an invalid device ID");
      const old = devices.get(id);
      const token = old?.pendingToken ?? registry.newToken();
      const payload = { wifi_ssid: options.ssid, wifi_pass: wifiPass, token, bridge };
      const command = `pebble.provision ${JSON.stringify(payload)}\n`;
      if (Buffer.byteLength(command) > 512) throw new CliError("Provisioning command exceeds the 512-byte USB limit");

      const host = string(info.ip);
      const metadata = { board: truncate(string(info.board), 32), host: isIP(host) ? host : old?.host };
      const grants = old?.grants ?? ["display" as const];
      devices.set(id, { ...metadata, grants, token: old?.token, pendingToken: token });
      save();
      try {
        await sendCommand(serial, command);
      } catch (error) {
        // When a reply is lost, an authenticated reconnect may use either token.
        if (error instanceof DeviceRejected && !old?.pendingToken) {
          if (old) devices.set(id, old);
          else devices.delete(id);
          save();
        }
        throw error;
      }
      devices.set(id, { ...metadata, grants, token });
      save();
      return id;
    } finally {
      if (serial.isOpen) await new Promise<void>((resolve) => serial.close(() => resolve()));
    }
  });
}
