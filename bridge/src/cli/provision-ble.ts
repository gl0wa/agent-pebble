import { readFile } from "node:fs/promises";
import { createInterface } from "node:readline";
import { setTimeout as delay } from "node:timers/promises";
import { CliError } from "../config.js";
import { array, record } from "../core/protocol.js";
import { DEVICE_ID, type DeviceRegistry } from "../device/registry.js";
import { establishSecurity1, wifiCommand, wifiResponse } from "./protocomm.js";
import { connectProvisioningGatt } from "./provision-gatt.js";
import { checkBridgeAddress, readWifiPassword } from "./provision.js";

function readTerminalPin(): Promise<string> {
  if (!process.stdin.isTTY) throw new CliError("Use a terminal or provide --pin-file <path> for the device PIN");
  process.stderr.write("Enter the six-digit PIN shown on the Pebble: ");
  // Terminal input enables editing and disables echo even with no output stream.
  const input = createInterface({ input: process.stdin, terminal: true });
  return new Promise<string>((resolve, reject) => {
    input.once("line", resolve);
    input.once("close", () => reject(new CliError("No device PIN entered")));
    input.once("SIGINT", () => reject(new CliError("BLE provisioning cancelled")));
  }).finally(() => {
    input.close();
    process.stderr.write("\n");
  });
}

async function readPin(path?: string): Promise<string> {
  const pin = path === undefined ? await readTerminalPin() : await readFile(path, "utf8")
    .then((value) => value.replace(/\r?\n$/u, ""))
    .catch(() => { throw new CliError("Could not read the device PIN file"); });
  if (!/^[0-9]{6}$/u.test(pin)) throw new CliError("The device PIN must be six digits");
  return pin;
}

function readJson(data: Buffer, endpoint: string): Record<string, unknown> {
  try {
    return record(JSON.parse(data.toString("utf8")));
  } catch {
    throw new CliError(`Invalid ${endpoint} response from the device`);
  }
}

export async function provisionBle(registry: DeviceRegistry, options: {
  ssid?: string; wifiPassFile?: string; bridge?: string; device?: string; pinFile?: string;
}): Promise<string> {
  const { ssid, device } = options;
  if (!ssid || Buffer.byteLength(ssid) > 32 || ssid.includes("\0")) {
    throw new CliError("BLE provisioning requires --ssid with 1 to 32 UTF-8 bytes");
  }
  if (device !== undefined && !DEVICE_ID.test(device)) throw new CliError("Use a Pebble ID for --device (pebble-xxxx)");
  const bridge = checkBridgeAddress(options.bridge ?? "auto");
  if (bridge.length > 63) throw new CliError("The bridge address must be at most 63 bytes");
  const password = await readWifiPassword(options.wifiPassFile) ?? "";
  if (Buffer.byteLength(password) > 63 || password.includes("\0")) {
    throw new CliError("The Wi-Fi password must be at most 63 UTF-8 bytes");
  }
  const pin = await readPin(options.pinFile);

  return registry.provisioning(async (devices, save) => {
    const gatt = await connectProvisioningGatt(device);
    try {
      const version = readJson(await gatt.exchange("proto-ver", Buffer.from("---")), "proto-ver");
      const pebble = record(version.pebble);
      const provisioning = record(version.prov);
      if (pebble.ver !== "1" || !array(pebble.cap).includes("pebble-token") || provisioning.sec_ver !== 1
          || array(provisioning.cap).includes("no_pop")) {
        throw new CliError("Device does not advertise compatible AgentPebble BLE provisioning with a PIN");
      }
      const crypt = await establishSecurity1((data) => gatt.exchange("prov-session", data), pin)
        .catch((error: unknown) => {
          const detail = error instanceof CliError ? `${error.message}. ` : "Security 1 handshake failed. ";
          throw new CliError(`${detail}Check the six-digit PIN shown on the device`);
        });

      const id = gatt.id;
      const previous = devices.get(id);
      const token = previous?.pendingToken ?? registry.newToken();
      devices.set(id, { ...previous, pendingToken: token });
      save();
      const request = crypt(Buffer.from(JSON.stringify({ token, bridge })));
      const reply = readJson(crypt(await gatt.exchange("pebble-token", request)), "pebble-token");
      if (reply.ok === false) {
        if (!previous?.pendingToken) {
          if (previous) devices.set(id, previous);
          else devices.delete(id);
          save();
        }
        throw new CliError("Device rejected its bridge settings");
      }
      if (reply.ok !== true || reply.device !== id) throw new CliError("Invalid pebble-token acknowledgement from the device");

      // The custom endpoint commits immediately, even if Wi-Fi provisioning fails later.
      devices.set(id, { ...previous, token, pendingToken: undefined });
      save();
      const configure = async (type: Parameters<typeof wifiCommand>[0]) => {
        const data = await gatt.exchange("prov-config", crypt(wifiCommand(type, ssid, password)));
        return wifiResponse(type, crypt(data));
      };
      await configure(2);
      await configure(4);
      const deadline = performance.now() + 60000;
      do {
        const { connected, host } = await configure(0);
        if (connected) {
          if (host) {
            devices.set(id, { token, board: previous?.board, host });
            save();
          }
          return id;
        }
        await delay(500);
      } while (performance.now() < deadline);
      throw new CliError("Timed out waiting for the device to join Wi-Fi");
    } finally {
      await gatt.close().catch(() => {});
    }
  });
}
