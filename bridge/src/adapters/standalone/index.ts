import { rmSync } from "node:fs";
import type { Server } from "node:http";
import { writePrivateFile } from "../../config.js";
import type { AdaptersConfig } from "../../core/config.js";
import { nowSeconds } from "../../core/protocol.js";
import type { AdapterEvent } from "../adapter.js";
import { PROVIDERS, SOURCES } from "./events.js";
import type { StandaloneProvider } from "./events.js";
import { startReceiver } from "./receiver.js";
import { StandaloneSessions } from "./sessions.js";
import { endpointPath, ensureSecret } from "./transport.js";

async function closeServer(server: Server): Promise<void> {
  const closed = new Promise<void>((resolve) => server.close(() => resolve()));
  server.closeAllConnections();
  await closed;
}

export class StandaloneHooks {
  private readonly sessions = new Map<StandaloneProvider, StandaloneSessions>();
  private listener?: { server: Server; port: number; configuredPort: number };
  private settings?: AdaptersConfig;
  private timer?: NodeJS.Timeout;

  constructor(private readonly dir: string, private readonly publish: (source: string, event: AdapterEvent) => void,
    private readonly remove: (source: string) => void) {}

  async configure(settings: AdaptersConfig): Promise<void> {
    const previous = this.listener;
    if (!previous) rmSync(endpointPath(this.dir), { force: true });
    if (!PROVIDERS.some((provider) => settings[provider])) {
      await this.close();
      return;
    }
    if (!previous || settings.port !== previous.configuredPort) {
      const secret = ensureSecret(this.dir);
      const listener = await startReceiver(settings.port, secret, (event) => {
        if (this.settings) this.sessions.get(event.provider)?.observe(event, nowSeconds(), this.settings);
      });
      try {
        this.writeEndpoint(listener.port, settings.dedupT3);
      } catch (error) {
        await closeServer(listener.server);
        throw error;
      }
      this.listener = { ...listener, configuredPort: settings.port };
      if (previous) await closeServer(previous.server);
    } else if (settings.dedupT3 !== this.settings?.dedupT3) {
      this.writeEndpoint(previous.port, settings.dedupT3);
    }

    this.settings = settings;
    for (const provider of PROVIDERS) {
      const { id } = SOURCES[provider];
      if (settings[provider] && !this.sessions.has(provider)) {
        this.sessions.set(provider, new StandaloneSessions(provider, (event) => this.publish(id, event)));
      }
      if (!settings[provider] && this.sessions.delete(provider)) this.remove(id);
    }
    this.sweep(true);
    this.timer ??= setInterval(() => this.sweep(), 1000);
  }

  async close(): Promise<void> {
    clearInterval(this.timer);
    this.timer = undefined;
    this.settings = undefined;
    for (const provider of this.sessions.keys()) this.remove(SOURCES[provider].id);
    this.sessions.clear();
    const listener = this.listener;
    if (!listener) return;
    this.listener = undefined;
    try {
      rmSync(endpointPath(this.dir), { force: true });
    } finally {
      await closeServer(listener.server);
    }
  }

  private writeEndpoint(port: number, dedupT3: boolean): void {
    writePrivateFile(endpointPath(this.dir), JSON.stringify({ port, dedupT3 }) + "\n");
  }

  private sweep(refresh = false): void {
    const settings = this.settings;
    if (!settings) return;
    const now = nowSeconds();
    for (const sessions of this.sessions.values()) sessions.sweep(now, settings, refresh);
  }
}
