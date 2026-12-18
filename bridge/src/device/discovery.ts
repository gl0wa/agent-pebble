import { randomBytes } from "node:crypto";
import { networkInterfaces } from "node:os";
import Bonjour from "bonjour-service";
import { DEVICE_PATH } from "../core/protocol.js";

export function interfaceKey(interfaces = networkInterfaces()): string {
  return Object.entries(interfaces).flatMap(([name, addresses]) =>
    (addresses ?? []).filter(a => !a.internal && a.family === "IPv4")
      .map(a => [name, a.address, a.netmask].join("/"))).sort().join(",");
}

// bonjour-service snapshots address records when publishing. Recreate its multicast
// socket as well as the records when a dock, VPN or wireless interface changes.
export function followInterfaces(publish: () => () => void, current = interfaceKey): () => void {
  let key = current();
  let stop = publish();
  const timer = setInterval(() => {
    const next = current();
    if (key === next) return;
    stop();
    stop = publish();
    key = next;
  }, 5000);
  timer.unref();
  return () => {
    clearInterval(timer);
    stop();
  };
}

export function advertiseBridge(port: number, bridgeId: string, warn: (message: string) => void): () => void {
  return followInterfaces(() => {
    const mdns = new Bonjour({}, () => warn("mDNS failed. Devices can connect using a fixed bridge address."));
    const suffix = randomBytes(4).toString("hex");
    mdns.publish({
      name: `AgentPebble-${suffix}`, host: `agentpebble-${suffix}.local`,
      type: "agentpebble", protocol: "tcp", port, disableIPv6: true, probe: false,
      txt: { v: "2", path: DEVICE_PATH, bridge_id: bridgeId },
    });
    return () => mdns.unpublishAll(() => mdns.destroy());
  });
}
