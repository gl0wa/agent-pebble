import { afterEach, expect, it, vi } from "vitest";
import { OFFER_MS, OFFER_RENEW_MS, Offers } from "../src/device/offers.js";

afterEach(() => vi.useRealTimers());

it("freezes snapshots and binds single use to the session, option and monotonic expiry", () => {
  vi.useFakeTimers({ toFake: ["performance"] });
  const session = new Offers<{ options: string[] }>();
  const other = new Offers<{ options: string[] }>();
  const source = { options: ["accept"] };
  const offer = session.issue("t_example", source);
  source.options.push("decline");
  expect(offer.snapshot.options).toEqual(["accept"]);
  expect(other.consume("t_example", offer.token)).toBeUndefined();
  expect(session.consume("t_example", offer.token, ({ options }) => options.includes("decline"))).toBeUndefined();
  vi.advanceTimersByTime(OFFER_MS - 1);
  expect(session.consume("t_example", offer.token)).toBe(offer);
  expect(session.consume("t_example", offer.token)).toBeUndefined();
  const expired = session.issue("t_example", source);
  vi.advanceTimersByTime(OFFER_MS);
  expect(session.consume("t_example", expired.token)).toBeUndefined();
});

it("renews a long-pending offer and keeps the previous token valid until its own expiry", () => {
  vi.useFakeTimers({ toFake: ["performance"] });
  const offers = new Offers<{ options: string[] }>();
  const snapshot = { options: ["accept"] };
  const first = offers.issue("t_example", snapshot);
  expect(offers.renewable("t_example")).toBe(false);
  vi.advanceTimersByTime(OFFER_RENEW_MS);
  expect(offers.renewable("t_example")).toBe(true);
  expect(offers.keys()).toEqual(["t_example"]);
  const second = offers.issue("t_example", snapshot);
  expect(second.token).not.toBe(first.token);
  expect(offers.get("t_example")).toBe(second);
  expect(offers.get("t_example", first.token)).toBe(first);
  vi.advanceTimersByTime(OFFER_MS - OFFER_RENEW_MS);
  expect(offers.get("t_example", first.token)).toBeUndefined();
  expect(offers.consume("t_example", second.token)).toBe(second);
  expect(offers.get("t_example")).toBeUndefined();
});

it("retires both tokens when either is consumed and drops the old one when the snapshot changes", () => {
  vi.useFakeTimers({ toFake: ["performance"] });
  const offers = new Offers<{ options: string[] }>();
  const first = offers.issue("t_example", { options: ["accept"] });
  vi.advanceTimersByTime(OFFER_RENEW_MS);
  const second = offers.issue("t_example", { options: ["accept"] });
  expect(offers.consume("t_example", first.token)).toBe(first);
  expect(offers.get("t_example", second.token)).toBeUndefined();
  const third = offers.issue("t_example", { options: ["accept"] });
  const changed = offers.issue("t_example", { options: ["accept", "decline"] });
  expect(offers.get("t_example", third.token)).toBeUndefined();
  expect(offers.get("t_example")).toBe(changed);
});
