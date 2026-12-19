import { diagnoseVoice } from "../voice/diagnostic.js";
import { parseArgs } from "node:util";
import { CliError, prepareConfig } from "../config.js";
import { readConfig } from "../core/config.js";
import { truncate } from "../core/limits.js";
import { VOICE_INTENTS } from "../core/protocol.js";
import { AUDIO_RATE, findExecutable, readWav, RECORDING_BYTES } from "../voice/audio.js";
import { resolveIntent } from "../voice/intent.js";
import { installModel, Whisper } from "../voice/whisper.js";
import { onSignals } from "./run.js";

export async function voiceCommand(dir: string, [command, ...args]: string[], print: (value: unknown) => void): Promise<void> {
  const { voice } = readConfig(dir);
  if (command === "setup") {
    parseArgs({ args });
    await setupVoice(dir, voice.model);
    print({ model: voice.model, verified: true });
    return;
  }
  if (command === "diagnose") {
    parseArgs({ args });
    const controller = new AbortController();
    const remove = onSignals(controller);
    try { print(await diagnoseVoice(dir, controller.signal)); } finally { remove(); }
    return;
  }
  requireWhisper();
  if (command !== "test") throw new CliError("Use pebble voice setup, pebble voice diagnose or pebble voice test <wav>");

  const { values, positionals: [path, ...extra] } = parseArgs({
    args, allowPositionals: true,
    options: { mode: { type: "string", default: "auto" }, focused: { type: "boolean" }, "free-text": { type: "boolean" } },
  });
  const mode = values.mode === "auto" ? values.mode : VOICE_INTENTS.find((intent) => intent === values.mode);
  if (!path || extra.length || !mode || (values["free-text"] && !values.focused)) {
    throw new CliError("Use pebble voice test <wav> [--mode auto|reply|answer|status|new] [--focused [--free-text]]");
  }
  const engine = new Whisper(dir, voice.model, voice.language);
  if (!engine.available()) throw new CliError("Run pebble voice setup to install the configured model");
  const audio = await readWav(path).catch(() => undefined);
  if (!audio || audio.rate !== AUDIO_RATE || audio.pcm.length > RECORDING_BYTES) {
    throw new CliError("Use a 16 kHz mono PCM16 WAV with at most 30 seconds of audio");
  }
  const controller = new AbortController();
  const removeSignals = onSignals(controller);
  try {
    const text = truncate(await engine.transcribe(audio.pcm, controller.signal), 280).trim();
    if (!text) throw new CliError("No speech recognized");
    print({ text, intent: resolveIntent(mode, text, Boolean(values.focused), Boolean(values["free-text"])) });
  } finally {
    removeSignals();
  }
}

function requireWhisper(): void {
  if (!findExecutable("whisper-cli")) throw new CliError("Install whisper-cli first (macOS: brew install whisper-cpp)");
}

export async function setupVoice(dir: string, model: Parameters<typeof installModel>[1],
  progress?: Parameters<typeof installModel>[2], signal?: AbortSignal): Promise<void> {
  requireWhisper();
  prepareConfig(dir);
  await installModel(dir, model, progress, signal);
}
