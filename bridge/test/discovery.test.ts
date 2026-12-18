import { afterEach, expect, it, vi } from "vitest";
import { followInterfaces, interfaceKey } from "../src/device/discovery.js";

afterEach(() => { vi.useRealTimers(); });

it("republishes across dock changes, link loss and recovery, and stops on shutdown", () => {
  vi.useFakeTimers();
  let key = "wireless";
  const events: string[] = [];
  const close = followInterfaces(() => {
    const name = key;
    events.push("start " + name);
    return () => events.push("stop " + name);
  }, () => key);
  for (key of ["wireless", "dock", "dock", "", "wireless"]) vi.advanceTimersByTime(5000);
  close();
  key = "dock";
  vi.advanceTimersByTime(5000);
  expect(events).toEqual(["start wireless", "stop wireless", "start dock", "stop dock",
    "start ", "stop ", "start wireless", "stop wireless"]);
});

it("tracks IPv4 interface and prefix changes independently of enumeration order", () => {
  const a = { family: "IPv4" as const, address: "192.0.2.1", internal: false,
    netmask: "255.255.255.0", cidr: null, mac: "" };
  const b = { ...a, address: "192.0.2.2" };
  const key = interfaceKey({ lan: [a, b] });
  expect(interfaceKey({ lan: [b, a], local: [{ ...a, internal: true }] })).toBe(key);
  expect(interfaceKey({ wifi: [a, b] })).not.toBe(key);
  expect(interfaceKey({ lan: [{ ...a, netmask: "255.255.0.0" }, b] })).not.toBe(key);
});
