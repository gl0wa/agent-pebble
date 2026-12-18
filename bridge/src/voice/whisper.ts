import { createHash } from "node:crypto";
import { accessSync, constants, createReadStream, createWriteStream, statSync } from "node:fs";
import { mkdir, mkdtemp, rename, rm, writeFile } from "node:fs/promises";
import { join } from "node:path";
import { pipeline } from "node:stream/promises";
import { CliError } from "../config.js";
import { findExecutable, inAudioTemp, PCM_BYTES_PER_SECOND, runAudioTool, wav } from "./audio.js";
import type { SpeechToText } from "./audio.js";

// SHA-256 is the LFS object ID published by whisper.cpp's official model repository.
const MODEL_SOURCE = "https://huggingface.co/ggerganov/whisper.cpp/resolve/5359861c739e955e79d9a303bcbc70fb988958b1";
export const WHISPER_MODELS = {
  "base.en": { bytes: 147964211, sha256: "a03779c86df3323075f5e796cb2ce5029f00ec8869eee3fdfb897afe36c6d002" },
  "small.en": { bytes: 487614201, sha256: "c6138d6d58ecc8322097e0f987c32f1be8bb0a18532a3f88f734d1bbf9c41e5d" },
  base: { bytes: 147951465, sha256: "60ed5bc3dd14eea856493d334349b405782ddcaf0028d4b5df4088345fba2efe" },
} as const;
export type WhisperModel = keyof typeof WHISPER_MODELS;

function modelFile(model: WhisperModel): string {
  return `ggml-${model}.bin`;
}

export class Whisper implements SpeechToText {
  private readonly file: string;

  constructor(dir: string, private readonly model: WhisperModel, private readonly language: string) {
    this.file = join(dir, "models", modelFile(model));
  }

  available(): boolean {
    if (!findExecutable("whisper-cli")) return false;
    try {
      const stat = statSync(this.file);
      accessSync(this.file, constants.R_OK);
      return stat.isFile() && stat.size === WHISPER_MODELS[this.model].bytes;
    } catch {
      return false;
    }
  }

  async transcribe(pcm: Buffer, signal: AbortSignal): Promise<string> {
    const executable = findExecutable("whisper-cli");
    if (!executable) throw new Error("whisper-cli is unavailable");
    return inAudioTemp(async (dir) => {
      const input = join(dir, "recording.wav");
      await writeFile(input, wav(pcm), { mode: 0o600, signal });
      // Whisper encodes 50 frames/s. Keep at least half the 7.68 s window for
      // padding to avoid repeated words near the end of short commands.
      const shortCommand = process.platform === "darwin" && process.arch === "arm64" &&
        this.model === "base.en" && pcm.length <= 3.84 * PCM_BYTES_PER_SECOND;
      const text = await runAudioTool(executable, [
        ...(shortCommand ? ["--audio-ctx", "384"] : []),
        "--model", this.file, "--language", this.language, "--no-timestamps", "--no-prints", "--file", input,
      ], signal);
      return text.replace(/\s+/gu, " ").trim();
    });
  }
}

async function verified(path: string, model: WhisperModel): Promise<boolean> {
  const expected = WHISPER_MODELS[model];
  try {
    const stat = statSync(path);
    if (!stat.isFile() || stat.size !== expected.bytes) return false;
    const hash = createHash("sha256");
    for await (const chunk of createReadStream(path)) hash.update(chunk);
    return hash.digest("hex") === expected.sha256;
  } catch {
    return false;
  }
}

export async function installModel(dir: string, model: WhisperModel,
  progress?: (bytes: number, total: number) => void, signal?: AbortSignal): Promise<void> {
  const models = join(dir, "models");
  await mkdir(models, { recursive: true, mode: 0o700 });
  const name = modelFile(model);
  const destination = join(models, name);
  if (await verified(destination, model)) return;
  const temporary = await mkdtemp(join(models, ".download-"));
  try {
    const expected = WHISPER_MODELS[model];
    const timeout = AbortSignal.timeout(10 * 60_000);
    const response = await fetch(`${MODEL_SOURCE}/${name}`, { signal: signal ? AbortSignal.any([signal, timeout]) : timeout });
    if (!response.ok || !response.body) throw new CliError("Could not download the official Whisper model");
    const path = join(temporary, name);
    const hash = createHash("sha256");
    let bytes = 0;
    const reader = response.body.getReader();
    async function* verifiedChunks() {
      try {
        while (true) {
          const { value, done } = await reader.read();
          if (done) break;
          bytes += value.length;
          if (bytes > expected.bytes) throw new CliError("Whisper model size did not match the official file");
          hash.update(value);
          yield value;
          progress?.(bytes, expected.bytes);
        }
      } finally {
        await reader.cancel().catch(() => {});
      }
    }
    await pipeline(verifiedChunks(), createWriteStream(path, { flags: "wx", mode: 0o600 }));
    if (bytes !== expected.bytes || hash.digest("hex") !== expected.sha256) {
      throw new CliError("Whisper model did not match the official SHA-256");
    }
    signal?.throwIfAborted();
    await rename(path, destination);
  } finally {
    await rm(temporary, { recursive: true, force: true });
  }
}
