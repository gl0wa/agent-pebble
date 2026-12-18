import { execFileSync } from "node:child_process";
import { connect, createServer, isIPv4, type Socket } from "node:net";
import { CliError } from "../config.js";
import { record } from "../core/protocol.js";

export const GATEWAY_PORT = 8790;

export function privateAddress(host: string): boolean {
  return isIPv4(host) && /^(?:10\.|192\.168\.|172\.(?:1[6-9]|2\d|3[01])\.|100\.(?:6[4-9]|[7-9]\d|1[01]\d|12[0-7])\.)/u.test(host);
}

// Resolve only a node listed by the local daemon. Never fall back to public DNS
// for a misspelled or unavailable tailnet peer.
export function tailnetAddress(name: string | undefined, status: unknown): string {
  const view = record(status);
  if (view.BackendState !== "Running") throw new CliError("Connect Tailscale before starting the private route");
  const normalize = (s: string) => s.toLowerCase().replace(/\.$/u, "");
  const nodes = name === undefined ? [view.Self] : Object.values(record(view.Peer));
  const matches = nodes.map(record).flatMap(node => {
    const ips = Array.isArray(node.TailscaleIPs) ? node.TailscaleIPs : [];
    const ip = ips.find((s): s is string => typeof s === "string" && privateAddress(s));
    if (!ip) return [];
    if (name === undefined || [node.HostName, node.DNSName, ip].some(s =>
      typeof s === "string" && normalize(s) === normalize(name))) return [ip];
    return [];
  });
  if (matches.length !== 1) throw new CliError("Expected one tailnet node with a private IPv4 address. Check tailscale status");
  return matches[0]!;
}

export function tailscale(name?: string): string {
  let status: unknown;
  try {
    status = JSON.parse(execFileSync("tailscale", ["status", "--json"], {
      encoding: "utf8", timeout: 5000, maxBuffer: 8 * 1024 * 1024, stdio: ["ignore", "pipe", "ignore"],
    }));
  } catch {
    throw new CliError("Cannot read tailscale status. Check the CLI and local daemon");
  }
  return tailnetAddress(name, status);
}

export function gatewayBind(value: string): string {
  if (value === "tailscale") return tailscale();
  if (value === "127.0.0.1" || privateAddress(value)) return value;
  throw new CliError("Use tailscale, a private IPv4 address or 127.0.0.1 for --gateway-listen");
}

// Deliberately separate from the registry and the HTTP management client. The
// gateway never terminates TLS and cannot select a destination from client data.
export async function forwardDevices(listen: string, port: number, target: string, targetPort = GATEWAY_PORT) {
  const clients = new Set<Socket>();
  const sources = new Map<string, { active: number; starts: number; since: number }>();
  const server = createServer(client => {
    const ip = client.remoteAddress;
    if (!ip || clients.size >= 64) return client.destroy();
    const now = performance.now();
    let source = sources.get(ip);
    if (!source) {
      if (sources.size >= 2048) {
        for (const [key, entry] of sources) {
          if (!entry.active && now - entry.since >= 60_000) sources.delete(key);
        }
        if (sources.size >= 2048) return client.destroy();
      }
      source = { active: 0, starts: 0, since: now };
      sources.set(ip, source);
    }
    if (now - source.since >= 60_000) {
      source.since = now;
      source.starts = 0;
    }
    if (source.active >= 8 || ++source.starts > 30) return client.destroy();
    source.active++;
    clients.add(client);
    let upstream: Socket | undefined;
    const deadline = setTimeout(() => client.destroy(), 5000);
    client.on("error", () => client.destroy());
    client.once("close", () => {
      clearTimeout(deadline);
      upstream?.destroy();
      clients.delete(client);
      source.active--;
    });
    // Wait for a TLS handshake record header, even if split across reads.
    const header = () => {
      const first: Buffer | null = client.read(5);
      if (!first) return;
      client.off("readable", header);
      if (first[0] !== 22 || first[1] !== 3 || first[2]! > 3 || !first.readUInt16BE(3)) {
        client.destroy();
        return;
      }
      upstream = connect({ host: target, port: targetPort });
      upstream.on("error", () => client.destroy());
      upstream.once("close", () => client.destroy());
      upstream.once("connect", () => {
        if (client.destroyed || !upstream) return;
        clearTimeout(deadline);
        client.setTimeout(90_000, () => client.destroy());
        upstream.write(first);
        client.pipe(upstream).pipe(client);
      });
    };
    client.on("readable", header);
  });
  server.maxConnections = 64;
  await new Promise<void>((resolve, reject) => {
    server.once("error", reject);
    server.listen(port, listen, () => { server.off("error", reject); resolve(); });
  });
  const bound = server.address();
  if (!bound || typeof bound === "string") throw new CliError("Could not bind gateway");
  return {
    port: bound.port,
    close: () => new Promise<void>(resolve => {
      server.close(() => resolve());
      for (const client of clients) client.destroy();
    }),
  };
}
