import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { once } from "node:events";
import { mkdir, mkdtemp, readFile, rm, writeFile } from "node:fs/promises";
import { createServer } from "node:http";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { test } from "node:test";
import { setTimeout as delay } from "node:timers/promises";

const chrome = process.env.CHROME_BIN ?? (process.platform === "darwin"
  ? "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome"
  : "google-chrome");
const screenshots = resolve(process.env.PEBBLE_SCREENSHOTS ?? join(tmpdir(), "agentpebble-web-wifi-screenshots"));
const files = new Map([
  ["/", ["index.html", "text/html"]],
  ["/icon.svg", ["../assets/icon.svg", "image/svg+xml"]],
  ["/flash.js", ["flash.js", "text/javascript"]],
  ["/wifi.js", ["wifi.js", "text/javascript"]],
  ["/serial.js", ["serial.js", "text/javascript"]],
  ["/style.css", ["style.css", "text/css"]],
  ["/vendor/install-button.js", ["vendor/install-button.js", "text/javascript"]],
]);

function mockSerial() {
  const mode = new URLSearchParams(location.search).get("mode");
  const state = { filters: null, opened: 0, closed: 0, provisioned: false, polls: 0, settingsMatch: false };
  if (mode === "unsupported") {
    Object.defineProperty(navigator, "serial", { value: undefined });
    window.serialMock = state;
    return;
  }
  const encoder = new TextEncoder();
  const decoder = new TextDecoder();
  const port = new EventTarget();
  port.open = async () => {
    state.opened += 1;
    let output;
    const emit = (line) => output.enqueue(encoder.encode(line));
    port.readable = new ReadableStream({ start(controller) { output = controller; } });
    port.writable = new WritableStream({
      write(bytes) {
        const line = decoder.decode(bytes);
        emit("I (400) wifi: periodic log\r\n");
        if (line === "pebble.info\n") {
          if (state.provisioned) state.polls += 1;
          const connected = state.polls >= 2 && mode !== "wifi-timeout";
          emit("PEBBLE_");
          emit("OK " + JSON.stringify({
            device: "pebble-test", board: "ws_amoled_175c", fw: "1.2.3",
            wifi: connected ? "connected" : state.provisioned ? "connecting" : "unconfigured",
            ip: connected ? "192.0.2.12" : null,
            bridge: "auto",
          }) + "\r\n");
        } else if (line.startsWith("pebble.wifi ")) {
          const settings = JSON.parse(line.slice("pebble.wifi ".length));
          state.settingsMatch = settings.action === mode && settings.wifi_ssid === "Travel" &&
            !("bridge" in settings) && (mode === "add" ? settings.wifi_pass === "example" : !("wifi_pass" in settings));
          emit("PEBBLE_OK {}\n");
        } else if (line.startsWith("pebble.provision ")) {
          const settings = JSON.parse(line.slice("pebble.provision ".length));
          const { wifi_ssid, wifi_pass, bridge } = settings;
          state.settingsMatch = line.split("\n").length === 2 && bytes.byteLength <= 512 &&
            Object.keys(settings).length === 3 && wifi_ssid === 'Test "network"' &&
            wifi_pass === "example\\value" && bridge === "auto";
          if (mode === "rejected") emit("PEBBLE_ERR test detail\n");
          if (mode === "rejected" || mode === "usb-timeout") return;
          state.provisioned = true;
          emit("PEBBLE_OK {}\n");
        } else {
          throw new Error("Unexpected mock serial command");
        }
      },
    });
  };
  port.close = async () => {
    if (port.readable.locked || port.writable.locked) throw new Error("USB streams must be unlocked before close");
    state.closed += 1;
  };
  Object.defineProperty(navigator, "serial", {
    value: { async requestPort({ filters }) { state.filters = filters; return port; } },
  });
  window.serialMock = state;
}

async function waitFor(check, timeout = 5000) {
  const deadline = performance.now() + timeout;
  do {
    const result = await check();
    if (result) return result;
    await delay(50);
  } while (performance.now() < deadline);
  assert.fail("Timed out waiting for " + check);
}

async function connectToChrome(profile) {
  const port = await waitFor(async () => {
    try {
      return (await readFile(join(profile, "DevToolsActivePort"), "utf8")).split("\n")[0];
    } catch (error) {
      if (error.code !== "ENOENT") throw error;
    }
  });
  const response = await fetch(`http://127.0.0.1:${port}/json/list`);
  const [tab] = await response.json();
  const socket = new WebSocket(tab.webSocketDebuggerUrl);
  await once(socket, "open");
  const pending = new Map();
  let id = 0;
  socket.addEventListener("message", (event) => {
    const message = JSON.parse(event.data);
    const request = pending.get(message.id);
    if (!request) return;
    pending.delete(message.id);
    if (message.error) request.reject(new Error(message.error.message));
    else request.resolve(message.result);
  });
  socket.addEventListener("close", () => {
    for (const request of pending.values()) request.reject(new Error("Chrome closed"));
  });
  const call = (method, params = {}) => new Promise((resolve, reject) => {
    pending.set(++id, { resolve, reject });
    socket.send(JSON.stringify({ id, method, params }));
  });
  const evaluate = async (expression) => {
    const { result, exceptionDetails } = await call("Runtime.evaluate", { expression, returnByValue: true });
    if (exceptionDetails) throw new Error(exceptionDetails.exception?.description ?? exceptionDetails.text);
    return result.value;
  };
  return { call, evaluate, close: () => socket.close() };
}

test("headless Chrome Wi-Fi setup using only mocked Web Serial", { timeout: 60_000 }, async (t) => {
  await mkdir(screenshots, { recursive: true });
  const profile = await mkdtemp(join(tmpdir(), "agentpebble-chrome-"));
  const server = createServer(async (req, res) => {
    try {
      const path = new URL(req.url, "http://localhost").pathname;
      if (path === "/manifest.json") {
        res.setHeader("Content-Type", "application/json");
        res.end(JSON.stringify({
          version: "v1.2.3",
          release_url: "/release",
          boards: { ws_amoled_175c: { manifest: "manifest-test.json" } },
        }));
      } else if (files.has(path)) {
        const [file, mime] = files.get(path);
        res.setHeader("Content-Type", mime);
        res.end(await readFile(new URL("../" + file, import.meta.url)));
      } else {
        res.writeHead(404).end();
      }
    } catch {
      res.writeHead(500).end();
    }
  });
  server.listen(0, "127.0.0.1");
  await once(server, "listening");
  const origin = `http://127.0.0.1:${server.address().port}`;
  const chromeProcess = spawn(chrome, [
    "--headless", "--disable-gpu", "--no-first-run", "--disable-background-networking",
    "--remote-debugging-port=0", "--window-size=1000,1200", `--user-data-dir=${profile}`, "about:blank",
  ], { stdio: "ignore" });
  const exited = once(chromeProcess, "close");
  let browser;
  try {
    await once(chromeProcess, "spawn");
    browser = await connectToChrome(profile);
    const { call, evaluate } = browser;
    await call("Page.enable");
    await call("Page.addScriptToEvaluateOnNewDocument", { source: `(${mockSerial.toString()})()` });
    const readStatus = () => evaluate('document.querySelector("#wifi-status")?.textContent');
    const waitForStatus = async (message, timeout) => {
      try {
        await waitFor(async () => (await readStatus())?.startsWith(message), timeout);
      } catch {
        assert.fail(`Expected status "${message}", got "${await readStatus()}" at ${await evaluate("location.href")}`);
      }
    };
    const text = (id) => evaluate(`document.getElementById(${JSON.stringify(id)}).textContent`);
    const snapshot = async (name) => {
      const { data } = await call("Page.captureScreenshot", { format: "png", captureBeyondViewport: true });
      await writeFile(join(screenshots, name + ".png"), Buffer.from(data, "base64"));
    };
    const navigate = async (mode) => {
      const { errorText } = await call("Page.navigate", { url: origin + "/?mode=" + mode });
      assert.equal(errorText, undefined);
      await waitFor(() => evaluate(`location.search === ${JSON.stringify("?mode=" + mode)} && !!window.serialMock`));
    };

    async function openPort(mode) {
      await navigate(mode);
      await waitForStatus("Connect your AgentPebble");
      await evaluate('document.querySelector("#wifi-connect").click()');
      await waitForStatus("Enter the network settings");
      assert.equal(await text("device-id"), "pebble-test");
      assert.equal(await text("device-board"), "ws_amoled_175c");
      assert.equal(await text("device-fw"), "1.2.3");
      assert.equal(await text("device-wifi"), "Not configured");
      assert.deepEqual(await evaluate("serialMock.filters"), [{ usbVendorId: 0x303a }]);
      assert.equal(await evaluate("serialMock.opened"), 1);
    }

    const scenarios = [
      ["success", "Wi-Fi connected.", 5000],
      ["rejected", "The device rejected the USB command.", 5000],
      ["usb-timeout", "The device did not reply over USB in time.", 6500],
      ["wifi-timeout", "Wi-Fi did not connect within 30 seconds.", 32_000],
    ];
    for (const [mode, message, timeout] of scenarios) {
      await t.test(mode, async () => {
        await openPort(mode);
        if (mode === "success") await snapshot("wifi-form");
        const started = performance.now();
        await evaluate(`{
          document.querySelector("#wifi-ssid").value = 'Test "network"';
          document.querySelector("#wifi-password").value = "example\\\\value";
          document.querySelector("#wifi-form").requestSubmit();
        }`);
        assert.equal(await evaluate('document.querySelector("#wifi-password").value'), "");
        await waitForStatus(message, timeout);
        await waitFor(() => evaluate("serialMock.closed === 1"));
        assert.equal(await evaluate("serialMock.settingsMatch"), true);
        assert.equal(await evaluate("localStorage.length + sessionStorage.length"), 0);
        assert.equal(await evaluate('document.querySelector("#wifi-next").hidden'), mode !== "success");
        if (mode === "success") {
          assert.equal(await text("device-wifi"), "Connected");
          assert.equal(await text("device-ip"), "192.0.2.12");
          assert.equal(await evaluate("serialMock.polls"), 2);
          assert.match(await text("wifi-next"), /pebble enroll --port <port>/);
        }
        if (mode === "usb-timeout") assert.ok(performance.now() - started >= 5000);
        if (mode === "wifi-timeout") {
          assert.ok(performance.now() - started >= 30_000);
          assert.equal(await text("device-wifi"), "Connecting");
        }
        await snapshot("wifi-" + mode);
      });
    }
    for (const action of ["add", "remove"]) {
      await t.test(action + " a network without changing enrollment", async () => {
        await openPort(action);
        await evaluate(`{
          const mode = document.querySelector("#wifi-mode");
          mode.value = "${action}";
          mode.dispatchEvent(new Event("change"));
          window.confirm = () => true;
          document.querySelector("#wifi-ssid").value = "Travel";
          if (mode.value === "add") document.querySelector("#wifi-password").value = "example";
          document.querySelector("#wifi-form").requestSubmit();
        }`);
        await waitForStatus(action === "add" ? "Network saved." : "Network removed.");
        await waitFor(() => evaluate("serialMock.closed === 1"));
        assert.equal(await evaluate("serialMock.settingsMatch"), true);
        assert.equal(await evaluate('document.querySelector("#wifi-password").value'), "");
        assert.equal(await evaluate('document.querySelector("#wifi-next").hidden'), true);
      });
    }
    await t.test("page hide closes the port", async () => {
      await openPort("hide");
      await evaluate('window.dispatchEvent(new Event("pagehide"))');
      await waitFor(() => evaluate("serialMock.closed === 1"));
      assert.equal(await evaluate('document.querySelector("#wifi-form").hidden'), true);
    });
    await t.test("unsupported browser", async () => {
      await navigate("unsupported");
      await waitForStatus("Web Serial not supported here.");
      assert.equal(await evaluate('document.querySelector("#wifi-connect").hidden'), true);
    });
  } finally {
    browser?.close();
    chromeProcess.kill();
    await exited.catch(() => {});
    server.closeAllConnections();
    server.close();
    await rm(profile, { recursive: true, force: true });
  }
});
