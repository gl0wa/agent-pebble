import { createInterface } from "node:readline";
import { CliError } from "../config.js";

export function readHiddenLine(prompt: string, fallback: string): Promise<string> {
  if (!process.stdin.isTTY) throw new CliError(fallback);
  process.stderr.write(`${prompt} `);
  // Readline enables editing in raw mode without echo when there is no output stream.
  const input = createInterface({ input: process.stdin, terminal: true, historySize: 0 });
  return new Promise<string>((resolve, reject) => {
    input.once("line", resolve);
    input.once("close", () => reject(new CliError("No input entered")));
    input.once("SIGINT", () => reject(new CliError("Input cancelled")));
  }).finally(() => {
    input.close();
    process.stderr.write("\n");
  });
}
