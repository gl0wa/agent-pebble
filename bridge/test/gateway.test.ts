import { once } from "node:events";
import { connect, createServer } from "node:net";
import { mkdtemp, rm } from "node:fs/promises";
import { expect, it, vi } from "vitest";
import { gatewayOptions } from "../src/cli/gateway.js";
import { StateStore } from "../src/core/state.js";
import { forwardDevices, gatewayBind, tailnetAddress } from "../src/device/gateway.js";
import { DeviceRegistry } from "../src/device/registry.js";
import { DeviceServer } from "../src/device/server.js";
import { deviceHello, deviceSocket, enrollFixture } from "./fixtures/device.js";

const node = { HostName: "desk", DNSName: "desk.example.", TailscaleIPs: ["fd00::1", "100.72.0.5"] };
const network = { BackendState: "Running", Self: node, Peer: { a: node } };

it("pins a unique daemon-reported node, including private Headscale ranges", () => {
  for (const name of [undefined, "desk", "Desk.Example", "100.72.0.5"]) {
    expect(tailnetAddress(name, network)).toBe("100.72.0.5");
  }
  expect(tailnetAddress("desk", { ...network, Peer: { a: { ...node, TailscaleIPs: ["10.0.0.8"] } } })).toBe("10.0.0.8");
  expect(() => tailnetAddress("unknown", network)).toThrow(/one tailnet/);
  expect(() => tailnetAddress("desk", { ...network, Peer: { a: node, b: node } })).toThrow(/one tailnet/);
  expect(() => tailnetAddress("desk", { ...network, BackendState: "Stopped" })).toThrow(/Connect/);
});

it("requires a fixed private destination and explicit public exposure", () => {
  expect(gatewayOptions(["--ssh"])).toEqual({ listen: "127.0.0.1", port: 8787, target: "127.0.0.1" });
  expect(gatewayOptions(["--wireguard", "10.8.0.2", "--listen", "0.0.0.0", "--public"]).target).toBe("10.8.0.2");
  for (const args of [[], ["--ssh", "--wireguard", "10.0.0.1"], ["--ssh", "--listen", "0.0.0.0"],
    ["--ssh", "--port", "8790"], ["--ssh", "--port", "0"], ["--wireguard", "203.0.113.1"]]) {
    expect(() => gatewayOptions(args)).toThrow();
  }
  for (const ip of ["0.0.0.0", "100.128.0.1", "172.32.0.1", "169.254.169.254", "example.org"]) {
    expect(() => gatewayBind(ip)).toThrow();
  }
});

it("authenticates through the relay without treating it as the management address, then resumes LAN", async () => {
  const dir = await mkdtemp("/tmp/pebble-gw-");
  const registry = new DeviceRegistry(dir);
  const pairing = enrollFixture(registry);
  const bridge = new DeviceServer(registry, new StateStore());
  const local = await bridge.start({ host: "127.0.0.1", port: 0, advertise: false });
  const upstream = await bridge.startGateway("127.0.0.1", 0);
  const gateway = await forwardDevices("127.0.0.1", 0, "127.0.0.1", upstream);
  const url = (port: number) => `wss://127.0.0.1:${port}/device`;
  try {
    const bad = deviceSocket(url(gateway.port), { ...pairing, k_link: "00".repeat(32) });
    await once(bad, "error");
    const remote = deviceSocket(url(gateway.port), pairing);
    const frames: string[] = [];
    remote.on("message", data => frames.push(JSON.parse(data.toString()).t));
    await once(remote, "open");
    remote.send(JSON.stringify(deviceHello(pairing)));
    await vi.waitFor(() => expect(frames).toContain("state"));
    expect(bridge.devices()[0]).toMatchObject({ connected: true, viaGateway: true, host: undefined });
    const direct = deviceSocket(url(local), pairing);
    await once(direct, "open");
    direct.send(JSON.stringify(deviceHello(pairing)));
    await vi.waitFor(() => {
      expect(remote.readyState).toBe(remote.CLOSED);
      expect(bridge.devices()[0]).toMatchObject({ connected: true, host: "127.0.0.1" });
    });
    direct.terminate();
  } finally {
    await gateway.close();
    await bridge.close();
    await rm(dir, { recursive: true, force: true });
  }
});

it("drops plaintext before dialing and forwards a fragmented TLS header byte-for-byte", async () => {
  const received: Buffer[] = [];
  let dials = 0;
  const server = createServer(socket => {
    dials++;
    socket.on("data", data => received.push(data));
  });
  server.listen(0, "127.0.0.1");
  await once(server, "listening");
  const target = server.address();
  if (!target || typeof target === "string") throw new Error();
  const gateway = await forwardDevices("127.0.0.1", 0, "127.0.0.1", target.port);
  try {
    const plain = connect(gateway.port, "127.0.0.1");
    plain.write("GET /device HTTP/1.1\r\n\r\n");
    await once(plain, "close");
    expect(dials).toBe(0);
    const client = connect(gateway.port, "127.0.0.1");
    const header = Buffer.from([22, 3, 1, 0, 3, 1, 2, 3]);
    client.write(header.subarray(0, 2));
    await once(client, "connect");
    client.write(header.subarray(2));
    await vi.waitFor(() => expect(Buffer.concat(received)).toEqual(header));
    client.destroy();
  } finally {
    await gateway.close();
    server.close();
  }
});

it("keeps local sessions available while the private address is unavailable and after retry", async () => {
  const dir = await mkdtemp("/tmp/pebble-gw-");
  const registry = new DeviceRegistry(dir);
  const pairing = enrollFixture(registry);
  const bridge = new DeviceServer(registry, new StateStore());
  const port = await bridge.start({ host: "127.0.0.1", port: 0, advertise: false });
  try {
    await expect(bridge.startGateway("127.0.0.1", port)).rejects.toMatchObject({ code: "EADDRINUSE" });
    const direct = deviceSocket(`wss://127.0.0.1:${port}/device`, pairing);
    await once(direct, "open");
    direct.send(JSON.stringify(deviceHello(pairing)));
    await vi.waitFor(() => expect(bridge.devices()[0]?.connected).toBe(true));
    await expect(bridge.startGateway("127.0.0.1", 0)).resolves.toBeGreaterThan(0);
    expect(direct.readyState).toBe(direct.OPEN);
    direct.terminate();
  } finally {
    await bridge.close();
    await rm(dir, { recursive: true, force: true });
  }
});

it("limits idle connections per address and reclaims the slots after close", async () => {
  const echo = createServer(socket => socket.pipe(socket));
  echo.listen(0, "127.0.0.1");
  await once(echo, "listening");
  const target = echo.address();
  if (!target || typeof target === "string") throw new Error();
  const gateway = await forwardDevices("127.0.0.1", 0, "127.0.0.1", target.port);
  try {
    const open = () => connect(gateway.port, "127.0.0.1");
    const clients = Array.from({ length: 8 }, open);
    await Promise.all(clients.map(client => once(client, "connect")));
    const extra = open();
    await once(extra, "close");
    for (const client of clients) client.destroy();
    const next = open();
    const prefix = Buffer.from([22, 3, 1, 0, 1, 1]);
    const reply: Buffer[] = [];
    next.on("data", data => reply.push(data));
    next.write(prefix);
    await vi.waitFor(() => expect(Buffer.concat(reply)).toEqual(prefix));
    next.destroy();
  } finally {
    await gateway.close();
    echo.close();
  }
});
