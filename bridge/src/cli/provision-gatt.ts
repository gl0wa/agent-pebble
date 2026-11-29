import type { Characteristic, Noble, Peripheral } from "@stoprocent/noble";
import { CliError } from "../config.js";

const SERVICE_UUID = "1775244d6b43439b877c060f2d9bed07";
const ADVERTISED_NAME = /^PROV_(pebble-[a-f0-9]{4})$/u;
const ENDPOINTS = ["proto-ver", "prov-session", "pebble-token", "prov-config"] as const;

type Endpoint = typeof ENDPOINTS[number];

export interface ProvisioningGatt {
  readonly id: string;
  exchange(endpoint: Endpoint, request: Buffer): Promise<Buffer>;
  close(): Promise<void>;
}

async function gattOperation<T>(action: string, run: () => Promise<T>, ms = 8000): Promise<T> {
  let timer: ReturnType<typeof setTimeout> | undefined;
  try {
    const timeout = new Promise<never>((_, reject) => {
      timer = setTimeout(() => reject(new CliError(`Timed out ${action}`)), ms);
    });
    return await Promise.race([Promise.resolve().then(run), timeout]);
  } catch (error) {
    if (error instanceof CliError) throw error;
    throw new CliError(`Bluetooth failed while ${action}`);
  } finally {
    clearTimeout(timer);
  }
}

async function discover(noble: Noble, target?: string): Promise<{ id: string; peripheral: Peripheral }> {
  const candidates = new Map<string, { id: string; peripheral: Peripheral }>();
  let found: (() => void) | undefined;
  let timer: ReturnType<typeof setTimeout> | undefined;
  const onDiscover = (peripheral: Peripheral) => {
    const id = ADVERTISED_NAME.exec(peripheral.advertisement.localName)?.[1];
    if (!id || peripheral.connectable === false || (target && target !== id)) return;
    candidates.set(peripheral.id, { id, peripheral });
    if (target) found?.();
  };
  noble.on("discover", onDiscover);
  try {
    await gattOperation("starting the Bluetooth scan", () => noble.startScanningAsync([], true));
    if (!target || candidates.size === 0) {
      await new Promise<void>((resolve) => {
        found = resolve;
        timer = setTimeout(resolve, target ? 12000 : 5000);
      });
    }
  } finally {
    clearTimeout(timer);
    noble.removeListener("discover", onDiscover);
    await gattOperation("stopping the Bluetooth scan", () => noble.stopScanningAsync(), 2000).catch(() => {});
  }
  const candidate = candidates.values().next().value;
  if (!candidate) throw new CliError("No matching PROV_pebble-* advertiser found. Put the device in BLE provisioning mode and retry");
  if (candidates.size > 1) throw new CliError("Several Pebbles are advertising. Use --device <pebble-xxxx> from the screen");
  return candidate;
}

function uuid(value: string): string {
  return value.replaceAll("-", "").toLowerCase();
}

async function discoverEndpoints(peripheral: Peripheral): Promise<Map<string, Characteristic>> {
  const advertisedServices = (peripheral.advertisement.serviceUuids ?? []).map(uuid);
  const services = await peripheral.discoverServicesAsync();
  const service = services.find((item) => uuid(item.uuid) === SERVICE_UUID)
    ?? services.find((item) => advertisedServices.includes(uuid(item.uuid)));
  if (!service) throw new CliError("Device is missing the Espressif provisioning service");
  const endpoints = new Map<string, Characteristic>();
  for (const characteristic of await service.discoverCharacteristicsAsync()) {
    if (!characteristic.properties.includes("read") || !characteristic.properties.includes("write")) continue;
    const descriptors = await characteristic.discoverDescriptorsAsync();
    // Espressif puts the endpoint name in the Characteristic User Description (0x2901).
    const description = descriptors.find((item) => ["2901", "0000290100001000800000805f9b34fb"].includes(uuid(item.uuid)));
    if (!description) continue;
    const name = (await description.readValueAsync()).toString("utf8");
    endpoints.set(name, characteristic);
  }
  for (const name of ENDPOINTS) {
    if (!endpoints.has(name)) throw new CliError(`Device is missing the ${name} provisioning endpoint`);
  }
  return endpoints;
}

export async function connectProvisioningGatt(target?: string): Promise<ProvisioningGatt> {
  let noble: Noble;
  try {
    ({ default: noble } = await import("@stoprocent/noble"));
  } catch {
    throw new CliError("Bluetooth support is unavailable. Install the bridge dependencies with npm ci");
  }
  // Native warnings may include Bluetooth addresses.
  noble.removeAllListeners("warning");
  let peripheral: Peripheral | undefined;
  const close = async () => {
    const connectedPeripheral = peripheral;
    try {
      if (connectedPeripheral?.state === "connecting") connectedPeripheral.cancelConnect();
      if (connectedPeripheral?.state === "connected") {
        await gattOperation("disconnecting Bluetooth", () => connectedPeripheral.disconnectAsync(), 2000);
      }
    } finally {
      noble.stop();
    }
  };
  try {
    await noble.waitForPoweredOnAsync(8000).catch(() => {
      throw new CliError("Bluetooth is unavailable. Turn it on and allow Bluetooth access for your terminal on macOS");
    });
    const candidate = await discover(noble, target);
    peripheral = candidate.peripheral;
    await gattOperation("connecting to the Pebble", () => candidate.peripheral.connectAsync(), 12000);
    const endpoints = await gattOperation("discovering the provisioning endpoints", () => discoverEndpoints(candidate.peripheral));
    return {
      id: candidate.id,
      async exchange(endpoint, request) {
        const characteristic = endpoints.get(endpoint)!;
        return gattOperation(`exchanging ${endpoint} data`, async () => {
          await characteristic.writeAsync(request, false);
          return characteristic.readAsync();
        });
      },
      close,
    };
  } catch (error) {
    await close().catch(() => {});
    throw error;
  }
}
