// Optional local worker. Only the explicit setup command can download model files.
import { env } from "@huggingface/transformers";
import { KokoroTTS } from "kokoro-js";

const setup = process.argv[2] === "--setup" && !process.send;
env.allowRemoteModels = setup;
if (!setup) globalThis.fetch = async () => { throw new Error("Offline speech worker"); };
const model = await KokoroTTS.from_pretrained("onnx-community/Kokoro-82M-v1.0-ONNX", {
  dtype: "q8", device: "cpu",
});
if (setup) {
  console.log("Local speech model ready");
} else {
  process.once("disconnect", () => process.exit(0));
  process.on("message", async ({ text, voice }) => {
    try {
      const result = await model.generate(text, { voice });
      // Keep the entire transfer bounded to the device's 20-second playback window.
      const audio = result.audio.subarray(0, 20 * result.sampling_rate);
      const pcm = Buffer.alloc(audio.length * 2);
      for (let i = 0; i < audio.length; i++) {
        pcm.writeInt16LE(Math.round(Math.min(1, Math.max(-1, audio[i])) * 32767), i * 2);
      }
      process.send({ pcm, rate: result.sampling_rate });
    } catch {
      process.send({ failed: true });
    }
  });
}
