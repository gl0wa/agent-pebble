import { execFile, spawn, spawnSync } from "node:child_process";
import { once } from "node:events";
import { mkdtemp, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { createInterface } from "node:readline";
import { setTimeout as delay } from "node:timers/promises";
import { fileURLToPath } from "node:url";
import { promisify } from "node:util";
import { expect, it } from "vitest";

const exec = promisify(execFile);
const cli = fileURLToPath(new URL("../bin/pebble", import.meta.url));
const label = "pebble-d00d";
const hasPty = ["darwin", "linux"].includes(process.platform) &&
  spawnSync("socat", ["-V"], { stdio: "ignore" }).status === 0;

it.skipIf(!hasPty).each(["provision", "enroll"] as const)(
  "can %s through a PTY with delayed, fragmented replies interleaved with logs",
  async (command) => {
    const dir = await mkdtemp(join(tmpdir(), "pebble-pty-"));
    const port = join(dir, "console");
    const socat = spawn("socat", ["-d", "-d", `pty,raw,echo=0,link=${port}`, "STDIO"]);
    const stopped = once(socat, "close").catch(() => {});
    const diagnostics = createInterface({ input: socat.stderr });
    const commands = createInterface({ input: socat.stdout });
    try {
      let ready = false;
      for await (const line of diagnostics) {
        if (line.includes("starting data transfer loop")) {
          ready = true;
          break;
        }
      }
      if (!ready) throw new Error("socat did not start the PTY");

      const respond = async () => {
        const lines = commands[Symbol.asyncIterator]();
        expect((await lines.next()).value).toBe("pebble.info");
        await delay(250);
        socat.stdin.write("I (0) demo: console ready\r\nPEBB");
        await delay(25);
        socat.stdin.write(`LE_OK ${JSON.stringify({ device: label, board: "round-demo" })}\r\n`);

        const line = (await lines.next()).value as string;
        const prefix = `pebble.${command} `;
        expect(line?.startsWith(prefix)).toBe(true);
        const payload = JSON.parse(line.slice(prefix.length));
        expect(payload.wifi_ssid).toBe("Example Wi-Fi");
        expect(payload.wifi_pass).toBe("example-pass");
        const ack = command === "enroll" ? { device_id: payload.device_id, gen: payload.gen } : {};
        socat.stdin.write(`PEBBLE_OK ${JSON.stringify(ack)}\r\n`);
        return ack.device_id ?? label;
      };
      const [{ stdout }, id] = await Promise.all([
        exec(process.execPath, [cli, command, "--port", port, "--ssid", "Example Wi-Fi"], {
          env: { ...process.env, XDG_CONFIG_HOME: dir, PEBBLE_WIFI_PASS: "example-pass" },
          timeout: 5000,
        }),
        respond(),
      ]);
      expect(stdout.trim()).toBe(command === "enroll" ? `Enrolled ${id}.` : `Provisioned ${id}.`);
    } finally {
      diagnostics.close();
      commands.close();
      socat.kill();
      await stopped;
      await rm(dir, { recursive: true, force: true });
    }
  },
  7000,
);

it("takes a success reply appended to a partial log line but never a mid-line error", async () => {
  const { replyStart } = await import("../src/cli/provision.js");
  expect(replyStart('E (1) esp-tls: connect error: ConnectioPEBBLE_OK {"gen":1}')).toBe('PEBBLE_OK {"gen":1}');
  expect(replyStart("W (5) wifi: retryPEBBLE_ERR busy")).toBe("W (5) wifi: retryPEBBLE_ERR busy");
  expect(replyStart("PEBBLE_ERR busy")).toBe("PEBBLE_ERR busy");
});
