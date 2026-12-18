import { spawn } from "node:child_process";
import { randomBytes } from "node:crypto";
import { accessSync, constants, statSync } from "node:fs";
import { mkdtemp, open, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { delimiter, join, resolve } from "node:path";
import { setTimeout as sleep } from "node:timers/promises";
import type { VoiceFrame } from "../core/protocol.js";

export const AUDIO_RATE = 16_000;
export const PCM_BYTES_PER_SECOND = AUDIO_RATE * 2;
export const AUDIO_FRAME_BYTES = 4096;
export const RECORDING_MS = 30_000;
export const RECORDING_BYTES = 30 * PCM_BYTES_PER_SECOND;
export const PLAYBACK_BYTES = 20 * PCM_BYTES_PER_SECOND;
const WAV_FILE_BYTES = 4 * 1024 * 1024;

export interface SpeechToText {
  available(): boolean;
  transcribe(pcm: Buffer, signal: AbortSignal): Promise<string>;
}

export interface TextToSpeech {
  available(): boolean;
  synthesize(text: string, signal: AbortSignal): Promise<Buffer>;
}

export function findExecutable(name: string): string | undefined {
  const directories = (process.env.PATH ?? "").split(delimiter).filter(Boolean);
  // LaunchAgents may have only system directories on PATH.
  if (process.platform === "darwin") directories.push("/opt/homebrew/bin", "/usr/local/bin", "/usr/bin");
  for (const directory of directories) {
    const path = resolve(directory, name);
    try {
      accessSync(path, constants.X_OK);
      if (statSync(path).isFile()) return path;
    } catch {
      // Try the next entry.
    }
  }
}

export async function inAudioTemp<T>(use: (dir: string) => Promise<T>): Promise<T> {
  const dir = await mkdtemp(join(tmpdir(), "agentpebble-voice-"));
  try {
    return await use(dir);
  } finally {
    await rm(dir, { recursive: true, force: true });
  }
}

export function runAudioTool(executable: string, args: string[], signal: AbortSignal, input?: string): Promise<string> {
  return new Promise((resolve, reject) => {
    signal.throwIfAborted();
    const child = spawn(executable, args, { signal, killSignal: "SIGKILL", stdio: ["pipe", "pipe", "ignore"] });
    const output: Buffer[] = [];
    let bytes = 0;
    let failed = false;
    const stop = () => { failed = true; child.kill("SIGKILL"); };
    const timer = setTimeout(stop, 60_000);
    child.stdout.on("data", (chunk: Buffer) => {
      if (failed) return;
      bytes += chunk.length;
      if (bytes > 128 * 1024) stop();
      else output.push(chunk);
    });
    child.on("error", () => { failed = true; });
    child.once("close", (code) => {
      clearTimeout(timer);
      if (code !== 0 || failed) reject(new Error("Local speech tool failed"));
      else resolve(Buffer.concat(output, bytes).toString("utf8"));
    });
    child.stdin.on("error", () => {});
    child.stdin.end(input);
  });
}

export function wav(pcm: Buffer): Buffer {
  const header = Buffer.alloc(44);
  header.write("RIFF");
  header.writeUInt32LE(36 + pcm.length, 4);
  header.write("WAVEfmt ", 8);
  header.writeUInt32LE(16, 16);
  header.writeUInt16LE(1, 20);
  header.writeUInt16LE(1, 22);
  header.writeUInt32LE(AUDIO_RATE, 24);
  header.writeUInt32LE(PCM_BYTES_PER_SECOND, 28);
  header.writeUInt16LE(2, 32);
  header.writeUInt16LE(16, 34);
  header.write("data", 36);
  header.writeUInt32LE(pcm.length, 40);
  return Buffer.concat([header, pcm]);
}

export async function readWav(path: string): Promise<{ pcm: Buffer; rate: number }> {
  const file = await open(path, constants.O_RDONLY | constants.O_NONBLOCK);
  try {
    const stat = await file.stat();
    if (!stat.isFile() || stat.size < 44 || stat.size > WAV_FILE_BYTES) throw new Error("Invalid WAV size");
    const data = Buffer.alloc(stat.size);
    if ((await file.read(data)).bytesRead !== data.length ||
        data.toString("ascii", 0, 4) !== "RIFF" || data.toString("ascii", 8, 12) !== "WAVE") {
      throw new Error("Invalid WAV header");
    }
    let rate: number | undefined;
    let pcm: Buffer | undefined;
    for (let offset = 12; offset + 8 <= data.length;) {
      const length = data.readUInt32LE(offset + 4);
      const start = offset + 8;
      if (start + length > data.length) throw new Error("Invalid WAV chunk");
      const chunk = data.toString("ascii", offset, offset + 4);
      if (chunk === "fmt ") {
        if (length < 16 || data.readUInt16LE(start) !== 1 || data.readUInt16LE(start + 2) !== 1 ||
            data.readUInt16LE(start + 14) !== 16) throw new Error("Expected mono PCM16 WAV");
        rate = data.readUInt32LE(start + 4);
      } else if (chunk === "data") {
        pcm = data.subarray(start, start + length);
      }
      offset = start + length + (length % 2);
    }
    if (!rate || rate > 192_000 || !pcm?.length || pcm.length % 2) throw new Error("Invalid PCM audio");
    return { pcm, rate };
  } finally {
    await file.close();
  }
}

export function playbackPcm({ pcm, rate }: { pcm: Buffer; rate: number }): Buffer {
  if (rate === AUDIO_RATE) return pcm.subarray(0, PLAYBACK_BYTES);
  // eSpeak NG produces mono PCM at its own sample rate.
  const samples = pcm.length / 2;
  const output = Buffer.alloc(Math.min(PLAYBACK_BYTES, 2 * Math.floor(samples * AUDIO_RATE / rate)));
  for (let i = 0; i < output.length / 2; i++) {
    const position = i * rate / AUDIO_RATE;
    const index = Math.floor(position);
    const from = pcm.readInt16LE(index * 2);
    const to = pcm.readInt16LE(Math.min(index + 1, samples - 1) * 2);
    output.writeInt16LE(Math.round(from + (to - from) * (position - index)), i * 2);
  }
  return output;
}

export class LocalSpeech implements TextToSpeech {
  available(): boolean {
    if (process.platform === "darwin") return Boolean(findExecutable("say"));
    return process.platform === "linux" && Boolean(findExecutable("espeak-ng"));
  }

  async synthesize(text: string, signal: AbortSignal): Promise<Buffer> {
    return inAudioTemp(async (dir) => {
      const output = join(dir, "speech.wav");
      if (process.platform === "darwin") {
        const say = findExecutable("say");
        if (!say) throw new Error("Speech synthesis is unavailable");
        // Request the device format directly, avoiding a second process and intermediate AIFF.
        await runAudioTool(say, ["-o", output, "--file-format=WAVE", "--data-format=LEI16@16000", "-f", "-"],
          signal, text.replace(/[[\]]/gu, ""));
      } else {
        const espeak = findExecutable("espeak-ng");
        if (process.platform !== "linux" || !espeak) throw new Error("Speech synthesis is unavailable");
        await runAudioTool(espeak, ["-w", output, "--stdin"], signal, text);
      }
      return playbackPcm(await readWav(output));
    });
  }
}

export async function streamSpeech(
  pcm: Buffer, send: (frame: VoiceFrame | Buffer) => boolean, signal: AbortSignal,
  wait: (ms: number, signal: AbortSignal) => Promise<unknown> = (ms, abort) => sleep(ms, undefined, { signal: abort }),
): Promise<void> {
  const length = Math.min(pcm.length - (pcm.length % 2), PLAYBACK_BYTES);
  const id = `a_${randomBytes(8).toString("hex")}`;
  if (!length || signal.aborted || !send({ t: "audio.start", id, rate: AUDIO_RATE })) return;
  // The board starts after 200 ms and has a four-second ring. Send a short
  // lead immediately, then follow elapsed audio time so timer jitter cannot accumulate.
  const lead = 5 * AUDIO_FRAME_BYTES;
  const start = performance.now();
  try {
    for (let offset = 0; offset < length; offset += AUDIO_FRAME_BYTES) {
      if (signal.aborted) return;
      const end = Math.min(offset + AUDIO_FRAME_BYTES, length);
      const delay = 1000 * (end - lead) / PCM_BYTES_PER_SECOND - (performance.now() - start);
      if (delay > 0) await wait(delay, signal);
      if (signal.aborted || !send(pcm.subarray(offset, end))) return;
    }
  } finally {
    send({ t: "audio.end", id });
  }
}
