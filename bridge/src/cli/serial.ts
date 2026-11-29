import { spawn } from "node:child_process";
import { once } from "node:events";
import { constants } from "node:fs";
import { open, type FileHandle } from "node:fs/promises";
import { Duplex } from "node:stream";
import { setTimeout as delay } from "node:timers/promises";
import { CliError } from "../config.js";

const BAUD_RATE = 115200;
const POLL_MS = 10;
const DARWIN_O_EXLOCK = 0x20; // <sys/fcntl.h>; Node does not expose this open flag.

export type ConsolePort = Pick<Duplex, "on" | "once" | "off" | "write">;

export async function openConsolePort(path: string): Promise<{ serial: ConsolePort; close: () => Promise<void> }> {
  if (process.platform === "darwin") {
    const serial = await openDarwinPort(path);
    return {
      serial,
      close: async () => {
        if (serial.closed) return;
        await new Promise<void>((resolve) => {
          serial.once("close", resolve);
          serial.destroy();
        });
      },
    };
  }

  const { SerialPort } = await import("serialport");
  const serial = new SerialPort({ path, baudRate: BAUD_RATE, autoOpen: false });
  await new Promise<void>((resolve, reject) => {
    serial.open((error) => error ? reject(new CliError("Could not open the USB console")) : resolve());
  });
  return {
    serial,
    close: async () => {
      if (serial.isOpen) await new Promise<void>((resolve) => serial.close(() => resolve()));
    },
  };
}

async function openDarwinPort(path: string): Promise<DarwinPort> {
  const { O_RDWR, O_NOCTTY, O_NONBLOCK } = constants;
  const file = await open(path, O_RDWR | O_NOCTTY | O_NONBLOCK | DARWIN_O_EXLOCK).catch(() => {
    throw new CliError("Could not open the USB console");
  });
  try {
    // Use the same open descriptor and leave DTR and RTS at their driver defaults.
    const stty = spawn("/bin/stty", [
      "raw", "-echo", "-hupcl", "-crtscts", "-ixon", "-ixoff", "-ixany",
      "-dsrflow", "-dtrflow", "-mdmbuf",
      "clocal", "cread", "cs8", "-parenb", "-cstopb", "min", "1", "time", "0", String(BAUD_RATE),
    ], { stdio: [file.fd, "ignore", "ignore"], timeout: 2000 });
    const [code] = await once(stty, "close");
    if (code !== 0) throw new Error("stty failed");
    return new DarwinPort(file);
  } catch {
    await file.close();
    throw new CliError("Could not configure the USB console");
  }
}

function retryable(error: unknown): boolean {
  const { code } = error as NodeJS.ErrnoException;
  return code === "EAGAIN" || code === "EWOULDBLOCK" || code === "EINTR";
}

// SerialPort 13's native readiness poll can stall on Node 26 (node-serialport#3151).
// Poll the nonblocking descriptor directly during these short console sessions.
class DarwinPort extends Duplex {
  constructor(private readonly file: FileHandle) {
    super();
  }

  override _read(): void {
    void this.readChunk().catch((error) => this.destroy(error));
  }

  private async readChunk(): Promise<void> {
    const buffer = Buffer.alloc(4096);
    while (!this.destroyed) {
      try {
        const { bytesRead } = await this.file.read(buffer);
        if (bytesRead === 0) this.destroy();
        else this.push(buffer.subarray(0, bytesRead));
        return;
      } catch (error) {
        if (!retryable(error)) throw error;
      }
      await delay(POLL_MS);
    }
  }

  override _write(chunk: Buffer, _encoding: BufferEncoding, callback: (error?: Error | null) => void): void {
    void this.writeAll(chunk).then(() => callback(), callback);
  }

  private async writeAll(chunk: Buffer): Promise<void> {
    let offset = 0;
    while (offset < chunk.length) {
      if (this.destroyed) throw new Error("USB console closed");
      try {
        const { bytesWritten } = await this.file.write(chunk, offset, chunk.length - offset);
        if (bytesWritten > 0) {
          offset += bytesWritten;
          continue;
        }
      } catch (error) {
        if (!retryable(error)) throw error;
      }
      await delay(POLL_MS);
    }
  }

  override _destroy(error: Error | null, callback: (error: Error | null) => void): void {
    void this.file.close().then(() => callback(error), (closeError) => callback(error ?? closeError));
  }
}
