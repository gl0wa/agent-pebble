import { join } from "node:path";
import { setTimeout as delay } from "node:timers/promises";
import { T3Adapter } from "../adapters/t3/index.js";
import { credentialReader } from "../adapters/t3/auth.js";
import { readConfig } from "../core/config.js";
import { t3TokenPath } from "../config.js";
import { HomeAssistant, readHomeConfig } from "./home.js";
import { lookupContext } from "./lookup.js";

/** No operate credential, model call, device connection or HA service endpoint is used here. */
export async function diagnoseVoice(dir: string, signal: AbortSignal): Promise<{
  environments: { catalogEntries: number; contextAvailable: boolean }[];
  lights: { readable: boolean }[];
}> {
  const { environments } = readConfig(dir);
  const controller = new AbortController();
  const combined = AbortSignal.any([signal, controller.signal]);
  const timer = setTimeout(() => controller.abort(), 12_000);
  const adapters = environments.map(entry => new T3Adapter({ ...entry,
    token: credentialReader(entry.tokenFile ?? (entry.url ? join(dir, `${entry.id}-token`) : t3TokenPath()), "orchestration:read"),
  }));
  const jobs = adapters.map(adapter => adapter.run(() => {}, combined).catch(() => {}));
  try {
    // Give all configured environments time to synchronize, including disconnected ones.
    await delay(4000, undefined, { signal: combined }).catch(() => {});
    const results = await Promise.all(adapters.map(async adapter => {
      const entries = adapter.contextCatalog();
      const entry = entries[0];
      const context = entry ? await lookupContext([adapter], { text: entry.title, environment: entry.env }, combined) : undefined;
      return { catalogEntries: entries.length, contextAvailable: context?.kind === "context" && !context.text.includes("unavailable") };
    }));
    const config = readHomeConfig(dir);
    const home = new HomeAssistant(() => config);
    const lights: { readable: boolean }[] = [];
    for (const light of config?.enabled ? config.lights.slice(0, 3) : []) {
      const result = await home.execute({ target: light.id, action: "state" }, () => false, combined);
      lights.push({ readable: result.startsWith("The light is") });
    }
    return { environments: results, lights };
  } finally { clearTimeout(timer); controller.abort(); await Promise.allSettled(jobs); }
}
