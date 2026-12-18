import { fork, type ChildProcess } from "node:child_process";
import { existsSync } from "node:fs";
import { LocalSpeech, playbackPcm } from "./audio.js";

export const SPEAKERS = ["system", "af_heart", "bf_emma", "bm_george"] as const;
export type Speaker = typeof SPEAKERS[number];

const worker = new URL("../../neural/worker.mjs", import.meta.url);

export class NeuralSpeech {
  private child?: ChildProcess;
  private idle?: NodeJS.Timeout;
  private busy = false;

  available(): boolean {
    return existsSync(new URL("node_modules/kokoro-js/package.json", worker));
  }

  private stop(): void {
    this.child?.kill("SIGKILL");
    this.child = undefined;
    clearTimeout(this.idle);
  }

  async speak(text: string, voice: Speaker, signal: AbortSignal): Promise<Buffer> {
    signal.throwIfAborted();
    if (this.busy) throw new Error("Speech worker busy");
    clearTimeout(this.idle);
    if (this.child && !this.child.connected) this.stop();
    const child = this.child ??= fork(worker, [], {
      execArgv: [], stdio: ["ignore", "ignore", "ignore", "ipc"], serialization: "advanced",
      env: { PATH: process.env.PATH },
    });
    child.ref();
    child.channel?.ref();
    this.busy = true;
    return new Promise<Buffer>((resolve, reject) => {
      const done = (pcm?: Buffer) => {
        if (!this.busy || child !== this.child) return;
        this.busy = false;
        clearTimeout(timeout);
        signal.removeEventListener("abort", fail);
        child.off("message", receive);
        child.off("exit", fail);
        child.off("error", fail);
        if (!pcm) {
          this.stop();
          reject(new Error("Local neural voice unavailable"));
        } else {
          child.unref();
          child.channel?.unref();
          this.idle = setTimeout(() => this.stop(), 90_000);
          this.idle.unref();
          resolve(pcm);
        }
      };
      const receive = (result: { rate?: number; pcm?: Buffer }) => {
        if (result?.rate !== 24_000 || !Buffer.isBuffer(result.pcm) || !result.pcm.length ||
            result.pcm.length % 2 || result.pcm.length > 960_000) return done();
        done(playbackPcm({ rate: result.rate, pcm: result.pcm }));
      };
      const fail = () => done();
      const timeout = setTimeout(fail, 15_000);
      child.once("exit", fail);
      child.once("error", fail);
      child.once("message", receive);
      signal.addEventListener("abort", fail, { once: true });
      child.send({ voice, text }, error => { if (error) fail(); });
    });
  }
}

export class SelectedSpeech extends LocalSpeech {
  private readonly neural = new NeuralSpeech();

  constructor(private readonly speaker: () => Speaker) { super(); }

  override available(): boolean {
    return this.speaker() === "system" ? super.available() : this.neural.available();
  }

  override synthesize(text: string, signal: AbortSignal): Promise<Buffer> {
    const voice = this.speaker();
    return voice === "system" ? super.synthesize(text, signal) : this.neural.speak(text, voice, signal);
  }
}
