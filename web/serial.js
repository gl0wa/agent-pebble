export const REPLY_TIMEOUT_MS = 5000;
const encoder = new TextEncoder();
const MAX_LOG_LINE = 8192;

export class SetupError extends Error {}

export function buildProvisionCommand(ssid, password, bridge = "auto", mode = "primary") {
  bridge = bridge.trim() || "auto";
  if (!ssid || ssid.includes("\0") || encoder.encode(ssid).length > 32) {
    throw new SetupError("Enter a network name of 1 to 32 UTF-8 bytes.");
  }
  if (password.includes("\0") || encoder.encode(password).length > 63) {
    throw new SetupError("Enter a Wi-Fi password of at most 63 UTF-8 bytes.");
  }
  if (mode === "primary" && bridge !== "auto") {
    const port = Number(bridge.slice(bridge.lastIndexOf(":") + 1));
    if (bridge.length > 63 || !/^(?:auto\+)?(?:[a-z0-9.-]+|\[[a-f0-9:]+\]):\d{1,5}$/i.test(bridge) ||
        port < 1 || port > 65535) {
      throw new SetupError("Use auto, host:port or auto+host:port up to 63 bytes, with a port from 1 to 65535.");
    }
  }
  if (!["primary", "add", "remove"].includes(mode)) throw new SetupError("Select a network action.");
  const primary = mode === "primary";
  const payload = primary ? { wifi_ssid: ssid, wifi_pass: password, bridge }
    : { action: mode, wifi_ssid: ssid, wifi_pass: mode === "add" ? password : undefined };
  const command = encoder.encode(`pebble.${primary ? "provision" : "wifi"} ${JSON.stringify(payload)}\n`);
  if (command.length > 512) {
    throw new SetupError("These settings exceed the 512-byte USB command limit after JSON escaping.");
  }
  return command;
}

// Older firmware can append a reply to a partial log line. Only a success reply (whose JSON is then
// validated) is taken from mid-line; errors must start the line so log text cannot fake one.
export function replyStart(line) {
  const at = line.indexOf("PEBBLE_OK ");
  return at > 0 && !line.startsWith("PEBBLE_ERR ") ? line.slice(at) : line;
}

export function parseReply(raw) {
  const line = replyStart(raw);
  if (line.startsWith("PEBBLE_ERR ")) {
    // Keep raw serial output out of the UI, including any credentials echoed by older firmware.
    throw new SetupError("The device rejected the USB command.");
  }
  if (!line.startsWith("PEBBLE_OK ")) return undefined;
  try {
    const data = JSON.parse(line.slice("PEBBLE_OK ".length));
    if (data && typeof data === "object" && !Array.isArray(data)) return data;
  } catch {
    // A JSON parser error can contain parts of the serial output.
  }
  throw new SetupError("The device sent an invalid USB response.");
}

export class ConsoleLines {
  #decoder = new TextDecoder();
  #tail = "";
  #discarding = false;

  push(bytes) {
    const lines = (this.#tail + this.#decoder.decode(bytes, { stream: true })).split("\n");
    this.#tail = lines.pop();
    if (this.#discarding && lines.length) {
      lines.shift();
      this.#discarding = false;
    }
    if (this.#tail.length > MAX_LOG_LINE) this.#discarding = true;
    if (this.#discarding) this.#tail = "";
    return lines.filter((line) => line.length <= MAX_LOG_LINE);
  }
}

export class UsbConsole {
  #port;
  #reader;
  #writer;
  #lines = new ConsoleLines();
  #pending;
  #closed = false;

  constructor(port) {
    this.#port = port;
    this.#reader = port.readable.getReader();
    this.#writer = port.writable.getWriter();
    void this.#readReplies();
  }

  async #readReplies() {
    try {
      for (;;) {
        const { value, done } = await this.#reader.read();
        if (done) break;
        for (const line of this.#lines.push(value)) {
          if (this.#pending) this.#handleReply(line);
        }
      }
    } catch {
      // The port can fail asynchronously, including while the form is idle.
    }
    this.#closed = true;
    this.#pending?.reject(new SetupError("The USB connection closed before the device replied."));
  }

  #handleReply(line) {
    try {
      const reply = parseReply(line);
      if (reply) {
        this.#pending.resolve(reply);
        this.#pending = undefined;
      }
    } catch (error) {
      this.#pending.reject(error);
      this.#pending = undefined;
    }
  }

  // Commands run one at a time. Close the session on a failed command so a late reply cannot
  // be mistaken for the next acknowledgement.
  async send(command, timeout = REPLY_TIMEOUT_MS) {
    if (this.#closed) throw new SetupError("The USB connection is closed. Connect the device to try again.");
    const response = new Promise((resolve, reject) => {
      this.#pending = { resolve, reject };
    });
    let timer;
    const deadline = new Promise((_, reject) => {
      timer = setTimeout(() => reject(new SetupError("The device did not reply over USB in time.")), timeout);
    });
    try {
      const [, reply] = await Promise.race([
        Promise.all([this.#writer.write(command), response]),
        deadline,
      ]);
      return reply;
    } finally {
      clearTimeout(timer);
      this.#pending = undefined;
    }
  }

  async close() {
    await Promise.allSettled([this.#reader.cancel(), this.#writer.abort()]);
    this.#reader.releaseLock();
    this.#writer.releaseLock();
    await this.#port.close();
  }
}
