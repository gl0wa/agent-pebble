import { isIPv4 } from "node:net";
import { parseArgs } from "node:util";
import { CliError } from "../config.js";
import { DEVICE_PORT } from "../core/protocol.js";
import { forwardDevices, GATEWAY_PORT, privateAddress, tailscale } from "../device/gateway.js";

export function gatewayOptions(args: string[]) {
  const { values } = parseArgs({ args, options: {
    tailscale: { type: "string" }, wireguard: { type: "string" }, ssh: { type: "boolean" },
    listen: { type: "string" }, port: { type: "string" }, public: { type: "boolean" },
  } });
  if ([values.tailscale, values.wireguard, values.ssh].filter(v => v !== undefined).length !== 1) {
    throw new CliError("Choose exactly one gateway backend: --tailscale <peer>, --wireguard <IP> or --ssh");
  }
  const listen = values.listen ?? "127.0.0.1";
  if (!isIPv4(listen) || (!values.public && listen !== "127.0.0.1" && !privateAddress(listen))) {
    throw new CliError("Choose a private --listen IPv4 address. Wildcard or public binding requires --public");
  }
  const port = values.port ?? String(DEVICE_PORT);
  if (!/^\d{1,5}$/u.test(port) || Number(port) < 1 || Number(port) > 65535) throw new CliError("Invalid gateway port");
  if (values.wireguard !== undefined && !privateAddress(values.wireguard)) {
    throw new CliError("Use the private IPv4 address of the WireGuard bridge");
  }
  const target = values.ssh ? "127.0.0.1" : values.wireguard ?? tailscale(values.tailscale);
  if (Number(port) === GATEWAY_PORT && (listen === target || listen === "0.0.0.0")) {
    throw new CliError("Use a different gateway port from the upstream listener");
  }
  return { listen, port: Number(port), target };
}

export async function gatewayCommand(args: string[]) {
  const { listen, port, target } = gatewayOptions(args);
  const gateway = await forwardDevices(listen, port, target);
  process.stdout.write(`Device gateway listening on port ${gateway.port}. TLS terminates at the bridge.\n`);
  await new Promise<void>(resolve => {
    const stop = () => {
      process.off("SIGTERM", stop);
      process.off("SIGINT", stop);
      void gateway.close().then(resolve);
    };
    process.once("SIGTERM", stop);
    process.once("SIGINT", stop);
  });
}
