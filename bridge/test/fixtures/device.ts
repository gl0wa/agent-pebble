import { constants } from "node:crypto";
import type { ConnectionOptions } from "node:tls";
import WebSocket from "ws";
import { DEVICE_CIPHER } from "../../src/device/transport.js";
import { type DeviceGrant, type DeviceRegistry, type EnrolledDevice, hex } from "../../src/device/registry.js";

export const DEVICE = "a".repeat(32);

export function enrollFixture(registry: DeviceRegistry, grants: DeviceGrant[] = ["display"]): EnrolledDevice {
  const device = { device_id: DEVICE, generation: 1, label: "pebble-a1b2", board: "round-demo",
    k_link: hex(32), k_admin: hex(32), grants };
  registry.update(({ devices }) => devices.set(DEVICE, device));
  return device;
}

export function deviceSocket(url: string, device: EnrolledDevice, overrides?: WebSocket.ClientOptions & Pick<ConnectionOptions, "pskCallback">): WebSocket {
  const options: WebSocket.ClientOptions & Pick<ConnectionOptions, "pskCallback"> = {
    minVersion: "TLSv1.2", maxVersion: "TLSv1.2", ciphers: DEVICE_CIPHER,
    secureOptions: constants.SSL_OP_NO_TICKET | constants.SSL_OP_NO_RENEGOTIATION,
    rejectUnauthorized: false,
    pskCallback: () => ({ identity: device.device_id, psk: Buffer.from(device.k_link, "hex") }),
    ...overrides,
  };
  return new WebSocket(url, options);
}

export function deviceHello(device: EnrolledDevice) {
  return { t: "hello", v: 1, device_id: device.device_id, gen: device.generation, tv: 2 };
}
