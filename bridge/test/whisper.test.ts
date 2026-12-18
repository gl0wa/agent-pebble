import { afterEach, expect, it, vi } from "vitest";
import { PCM_BYTES_PER_SECOND, runAudioTool } from "../src/voice/audio.js";
import { Whisper } from "../src/voice/whisper.js";

vi.mock(import("../src/voice/audio.js"), async (original) => ({
  ...await original(),
  findExecutable: () => "whisper-cli",
  runAudioTool: vi.fn(async () => "  Run the tests.\n"),
}));

afterEach(() => {
  vi.unstubAllGlobals();
  vi.clearAllMocks();
});

const limit = 3.84 * PCM_BYTES_PER_SECOND;

it.each([
  ["darwin", "arm64", "base.en", limit, true],
  ["darwin", "arm64", "base.en", limit + 2, false],
  ["darwin", "arm64", "small.en", limit, false],
  ["darwin", "arm64", "base", limit, false],
  ["darwin", "x64", "base.en", limit, false],
  ["linux", "arm64", "base.en", limit, false],
] as const)("selects the audio context for %s %s %s with %i bytes", async (platform, arch, model, bytes, short) => {
  vi.stubGlobal("process", Object.create(process, { platform: { value: platform }, arch: { value: arch } }));
  const engine = new Whisper("example", model, "en");
  const signal = new AbortController().signal;
  await expect(engine.transcribe(Buffer.alloc(bytes), signal)).resolves.toBe("Run the tests.");
  const args = vi.mocked(runAudioTool).mock.calls[0]![1];
  if (short) expect(args[args.indexOf("--audio-ctx") + 1]).toBe("384");
  else expect(args).not.toContain("--audio-ctx");
});
