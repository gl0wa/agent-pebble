import { constants } from "node:fs";
import { open } from "node:fs/promises";
import { fileURLToPath } from "node:url";
import { CliError } from "../config.js";
import { legacyUpload, manage } from "../device/http-management.js";
import { managementTarget } from "./management-target.js";

// A fixed, bounded snapshot ensures the bytes hashed and uploaded are identical.
export const MAX_IMAGE = 16 * 1024 * 1024;
const DEFAULT_BIN = fileURLToPath(new URL("../../../firmware/build/agentpebble.bin", import.meta.url));

async function readImage(path: string): Promise<Buffer> {
  const file = await open(path, constants.O_RDONLY | constants.O_NONBLOCK)
    .catch(() => { throw new CliError("Firmware binary is missing. Build firmware or pass --bin."); });
  try {
    const stat = await file.stat();
    const { size } = stat;
    if (!stat.isFile() || !size || size > MAX_IMAGE) throw new CliError("Firmware binary must be a regular file of 1 byte to 16 MiB");
    const artifact = Buffer.alloc(size);
    let read = 0;
    while (read < size) {
      const { bytesRead } = await file.read({ buffer: artifact, offset: read, length: size - read });
      if (!bytesRead) throw new CliError("Firmware binary changed while reading");
      read += bytesRead;
    }
    const after = await file.stat();
    if (after.size !== size || after.mtimeMs !== stat.mtimeMs) throw new CliError("Firmware binary changed while reading");
    return artifact;
  } finally {
    await file.close();
  }
}

type OtaTarget = Parameters<typeof managementTarget>[0] & {
  allowDowngrade?: boolean; progress: (sent: number, total: number) => void;
};

export async function ota(input: OtaTarget & { bin?: string }): Promise<void> {
  if (input.legacyV1 && input.allowDowngrade) throw new CliError("Legacy OTA does not support --allow-downgrade");
  await uploadFirmware(input, await readImage(input.bin ?? DEFAULT_BIN));
}

export async function uploadFirmware(input: OtaTarget, artifact: Buffer): Promise<void> {
  if (!artifact.length || artifact.length > MAX_IMAGE) throw new CliError("Firmware binary must be 1 byte to 16 MiB");
  const { bridge_id, device, base } = await managementTarget(input);
  const result = "legacy" in device
    ? await legacyUpload(base, device.device_id, device.token, artifact, input.progress)
    : await manage(base, { ...device, bridge_id }, "/ota", artifact, input.allowDowngrade ? "allow-downgrade" : "-", input.progress);
  if (result.ok !== true) throw new CliError("The device did not acknowledge the firmware update");
}

export async function deviceManagement(input: Parameters<typeof managementTarget>[0], route: "/info" | "/reboot") {
  const { bridge_id, device, base } = await managementTarget(input);
  if ("legacy" in device) throw new CliError("Enroll the device over USB to use authenticated management");
  const result = await manage(base, { ...device, bridge_id }, route);
  if (route === "/reboot" && result.ok !== true) throw new CliError("The device did not acknowledge reboot");
  return result;
}
