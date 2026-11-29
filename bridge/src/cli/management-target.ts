import { isIP } from "node:net";
import Bonjour from "bonjour-service";
import { CliError } from "../config.js";
import { record } from "../core/protocol.js";
import { BridgeUnavailable, controlRequest } from "../device/control.js";
import { DEVICE_ID, type DeviceRecord, type DeviceRegistry } from "../device/registry.js";

function address(host: string): URL {
  try {
    const ipv6 = isIP(host) === 6;
    if (!ipv6 && !/^(?:[a-z\d.-]+|\[[a-f\d:]+\])(?::\d+)?$/iu.test(host)) throw new Error();
    const url = new URL(`http://${ipv6 ? `[${host}]` : host}`);
    if (url.port === "0") throw new Error();
    return url;
  } catch {
    throw new CliError("Use a device ID, hostname or IP address for device management");
  }
}

async function liveAddresses(dir: string): Promise<Map<string, string>> {
  const live = new Map<string, string>();
  try {
    for await (const response of controlRequest(dir, { command: "devices" })) {
      if (!Array.isArray(response)) break;
      for (const value of response) {
        const row = record(value);
        if (row.connected === true && typeof row.id === "string" && typeof row.host === "string" && isIP(row.host)) {
          live.set(row.id, row.host);
        }
      }
    }
  } catch (error) {
    if (!(error instanceof BridgeUnavailable)) throw error;
  }
  return live;
}

async function discover(device: DeviceRecord): Promise<URL | undefined> {
  const bonjour = new Bonjour({}, () => {});
  try {
    return await new Promise<URL | undefined>((resolve) => {
      const timer = setTimeout(resolve, 1200);
      bonjour.find({ type: "agentpebble-dev", protocol: "tcp" }, (service) => {
        const advertised: unknown = record(service.txt).device_id;
        if (advertised !== undefined ? advertised !== device.device_id
            : service.name !== device.device_id && service.name !== device.label) return;
        const host = service.addresses?.find((ip) => isIP(ip) === 4) ??
          service.addresses?.find((ip) => isIP(ip) === 6 && !ip.includes("%")) ?? service.host;
        try {
          const found = address(`${isIP(host) === 6 ? `[${host}]` : host}:${service.port}`);
          clearTimeout(timer);
          resolve(found);
        } catch {
          // The next advertisement may have a usable address.
        }
      });
    });
  } finally {
    bonjour.destroy();
  }
}

export async function managementTarget(input: { target: string; dir: string; registry: DeviceRegistry; legacyV1?: boolean }) {
  const { bridge_id, devices } = input.registry.snapshot();
  const live = await liveAddresses(input.dir);
  const registered = [...devices.values()].filter((device) => ("legacy" in device) === Boolean(input.legacyV1));
  const name = input.target.toLowerCase().replace(/\.local\.?$/u, "");
  const exact = devices.get(name);
  const labels = exact ? [exact] : [...devices.values()].filter((device) => device.label.toLowerCase() === name);
  if (labels.length > 1) throw new CliError("Several devices share that label. Use its registered device ID");
  let device = labels[0];
  let base: URL;
  if (device) {
    if (("legacy" in device) !== Boolean(input.legacyV1)) {
      throw new CliError("Use --legacy-v1 only for OTA to a registered v1 device");
    }
    const host = live.get(device.device_id);
    const defaultName = /^[a-z0-9-]+$/iu.test(device.label) ? device.label : device.device_id;
    base = host ? address(host) : await discover(device) ?? address(`${defaultName}.local`);
  } else {
    if (DEVICE_ID.test(name)) throw new CliError("That device ID is not registered");
    base = address(input.target);
    const host = base.hostname.replace(/^\[|\]$/gu, "");
    const candidates = registered.filter((entry) =>
      host === (live.get(entry.device_id) ?? ("legacy" in entry ? entry.host : undefined)) ||
      host.replace(/\.local\.?$/u, "") === entry.label.toLowerCase());
    device = candidates.length === 1 ? candidates[0] : registered.length === 1 ? registered[0] : undefined;
  }
  if (!device) throw new CliError("Could not select one registered device. Use its device ID");
  return { bridge_id, device, base };
}
