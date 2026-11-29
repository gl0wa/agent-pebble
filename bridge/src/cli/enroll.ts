import { createHash, createHmac } from "node:crypto";
import { CliError } from "../config.js";
import { string } from "../core/protocol.js";
import {
  DEVICE_ID, LEGACY_ID, V2_ID, generation, hex, type DeviceRegistry, type PendingDevice,
} from "../device/registry.js";
import { checkBridgeAddress, DeviceRejected, validateConsoleCommand, wifiFields, withConsole, type WifiOptions } from "./provision.js";

export async function enroll(registry: DeviceRegistry, options: WifiOptions & { port: string; bridge?: string }): Promise<string> {
  const wifi = await wifiFields(options);
  return withConsole(options.port, async (send) => {
    const info = await send("pebble.info\n");
    const reported = string(info.device_id, string(info.device));
    const label = string(info.label, string(info.device, reported));
    const board = string(info.board);
    if (!DEVICE_ID.test(reported) || !label || !board || Buffer.byteLength(label) > 64 ||
        Buffer.byteLength(board) > 32 || /[\x00-\x1f\x7f]/u.test(label + board)) {
      throw new CliError("USB console reported invalid enrollment metadata");
    }
    const reportedGeneration = info.gen ?? info.generation;
    if (reportedGeneration !== undefined && reportedGeneration !== 0 && !generation(reportedGeneration)) {
      throw new CliError("USB console reported an invalid enrollment generation");
    }
    const console = createHash("sha256").update(JSON.stringify([options.port, label, board])).digest("hex");
    const bridge = checkBridgeAddress(options.bridge ?? (string(info.bridge) || "auto"));
    if (Buffer.byteLength(bridge) > 63) throw new CliError("The bridge address must be at most 63 bytes");
    const wifiAndBridge = { bridge, ...wifi };
    const fingerprint = (device: PendingDevice) => createHmac("sha256", Buffer.from(device.k_admin, "hex"))
      .update(JSON.stringify(wifiAndBridge)).digest("hex");

    const staged = registry.update(({ bridge_id, devices, pending }) => {
      const active = devices.get(reported);
      let device = pending.get(reported) ??
        [...pending.values()].find((entry) => entry.console === console && LEGACY_ID.test(reported));
      const retry = Boolean(device);
      if (device) {
        if (device.fingerprint !== fingerprint(device)) {
          throw new CliError("Retry the pending enrollment with the same bridge address and Wi-Fi settings");
        }
        if (generation(reportedGeneration) && reportedGeneration > device.generation) {
          throw new CliError("The device generation is newer than its pending enrollment");
        }
      } else {
        const current = active && !("legacy" in active) ? active : undefined;
        const next = Math.max(current?.generation ?? 0, generation(reportedGeneration) ? reportedGeneration : 0) + 1;
        if (!generation(next)) throw new CliError("The device enrollment generation is exhausted");
        device = {
          device_id: V2_ID.test(reported) ? reported : hex(16),
          label, board, generation: next, k_link: hex(32), k_admin: hex(32),
          grants: current?.grants ?? ["display"], console, fingerprint: "",
          previous: active && "legacy" in active ? active.device_id : undefined,
        };
        device.fingerprint = fingerprint(device);
      }
      const command = `pebble.enroll ${JSON.stringify({
        v: 2, gen: device.generation, bridge_id, device_id: device.device_id,
        k_link: device.k_link, k_admin: device.k_admin, ...wifiAndBridge,
      })}\n`;
      validateConsoleCommand(command);
      pending.set(device.device_id, device);
      return { bridge_id, device, command, retry };
    });

    const { device } = staged;
    const matches = (entry: PendingDevice | undefined) =>
      entry?.generation === device.generation && entry.k_link === device.k_link && entry.k_admin === device.k_admin;
    const acknowledgement = await send(staged.command).catch((error: unknown) => {
      if (error instanceof DeviceRejected && !staged.retry) {
        registry.update(({ pending }) => {
          if (matches(pending.get(device.device_id))) pending.delete(device.device_id);
        });
      }
      throw error;
    });
    if (acknowledgement.device_id !== device.device_id || acknowledgement.gen !== device.generation) {
      throw new CliError("USB enrollment acknowledgement did not match the pending device and generation");
    }

    return registry.update(({ bridge_id, devices, pending }) => {
      if (bridge_id !== staged.bridge_id || !matches(pending.get(device.device_id))) {
        throw new CliError("The pending enrollment changed before it could be promoted");
      }
      const active = devices.get(device.device_id);
      const grants = active && !("legacy" in active) ? active.grants : ["display" as const];
      devices.set(device.device_id, {
        device_id: device.device_id, generation: device.generation, k_link: device.k_link, k_admin: device.k_admin,
        label: device.label, board: device.board, grants,
      });
      if (device.previous) devices.delete(device.previous);
      pending.delete(device.device_id);
      return device.device_id;
    });
  });
}
