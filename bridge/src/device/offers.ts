import { randomBytes } from "node:crypto";

export const OFFER_MS = 120_000;
/** A still-pending request gets a fresh token once its offer is half-way to expiry. */
export const OFFER_RENEW_MS = OFFER_MS / 2;

export interface Offer<T> {
  readonly token: string;
  readonly snapshot: T;
  readonly issued: number;
  readonly expires: number;
}

/**
 * Single-use offers keyed by task. Renewal mints a new token for the same frozen snapshot and keeps the
 * previous one valid until its own expiry, so a hold that started before the device saw the new token
 * still lands. Consuming either token retires both.
 */
export class Offers<T> {
  private readonly items = new Map<string, Offer<T>[]>();

  issue(key: string, snapshot: T): Offer<T> {
    const live = this.live(key);
    const current = live.at(-1);
    const same = current !== undefined && JSON.stringify(current.snapshot) === JSON.stringify(snapshot);
    if (same && performance.now() - current.issued < OFFER_RENEW_MS) return current;
    const now = performance.now();
    const offer = { token: randomBytes(16).toString("hex"), snapshot: structuredClone(snapshot),
      issued: now, expires: now + OFFER_MS };
    this.items.set(key, same ? [current, offer] : [offer]);
    return offer;
  }

  /** The live offer carrying `token`, or the newest live offer when no token is given. */
  get(key: string, token?: unknown): Offer<T> | undefined {
    const live = this.live(key);
    return token === undefined ? live.at(-1) : live.find((offer) => offer.token === token);
  }

  /** True when the newest offer for `key` is due for a fresh token. */
  renewable(key: string): boolean {
    const current = this.live(key).at(-1);
    return current !== undefined && performance.now() - current.issued >= OFFER_RENEW_MS;
  }

  keys(): string[] { return [...this.items.keys()].filter((key) => this.live(key).length); }

  consume(key: string, token: unknown, validate?: (snapshot: T) => boolean): Offer<T> | undefined {
    const offer = this.get(key, token);
    if (!offer || typeof token !== "string" || (validate && !validate(offer.snapshot))) return;
    this.items.delete(key);
    return offer;
  }

  retain(validate: (key: string, snapshot: T) => boolean): void {
    for (const key of [...this.items.keys()]) {
      const current = this.live(key).at(-1);
      if (current && !validate(key, current.snapshot)) this.items.delete(key);
    }
  }

  delete(key: string): void { this.items.delete(key); }

  clear(): void { this.items.clear(); }

  private live(key: string): Offer<T>[] {
    const now = performance.now();
    const live = (this.items.get(key) ?? []).filter((offer) => offer.expires > now);
    if (live.length) this.items.set(key, live);
    else this.items.delete(key);
    return live;
  }
}
