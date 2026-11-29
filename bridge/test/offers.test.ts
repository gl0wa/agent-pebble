import { afterEach, expect, it, vi } from "vitest";
import { OFFER_MS, Offers } from "../src/device/offers.js";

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
