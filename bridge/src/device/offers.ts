import { randomBytes } from "node:crypto";

export const OFFER_MS = 120_000;

export interface Offer<T> {
  readonly token: string;
  readonly snapshot: T;
  readonly expires: number;
}

export class Offers<T> {
  private readonly items = new Map<string, Offer<T>>();

  issue(key: string, snapshot: T): Offer<T> {
    const current = this.get(key);
    if (current && JSON.stringify(current.snapshot) === JSON.stringify(snapshot)) return current;
    const offer = { token: randomBytes(16).toString("hex"), snapshot: structuredClone(snapshot),
      expires: performance.now() + OFFER_MS };
    this.items.set(key, offer);
    return offer;
  }

  get(key: string): Offer<T> | undefined {
    const current = this.items.get(key);
    if (current && current.expires > performance.now()) return current;
    this.items.delete(key);
  }

  consume(key: string, token: unknown, validate?: (snapshot: T) => boolean): Offer<T> | undefined {
    const offer = this.get(key);
    if (!offer || offer.token !== token || (validate && !validate(offer.snapshot))) return;
    this.items.delete(key);
    return offer;
  }

  retain(validate: (key: string, snapshot: T) => boolean): void {
    for (const [key] of this.items) {
      const offer = this.get(key);
      if (offer && !validate(key, offer.snapshot)) this.items.delete(key);
    }
  }

  delete(key: string): void { this.items.delete(key); }

  clear(): void { this.items.clear(); }
}
