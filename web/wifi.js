import { buildProvisionCommand, REPLY_TIMEOUT_MS, SetupError, UsbConsole } from "./serial.js";

const INFO = new TextEncoder().encode("pebble.info\n");
const WIFI_TIMEOUT_MS = 30_000;
const POLL_INTERVAL_MS = 1000;
const status = document.querySelector("#wifi-status");
const connect = document.querySelector("#wifi-connect");
const disconnect = document.querySelector("#wifi-disconnect");
const flash = document.querySelector("#installer [slot=activate]");
const form = document.querySelector("#wifi-form");
const fields = document.querySelector("#wifi-fields");
const ssid = document.querySelector("#wifi-ssid");
const password = document.querySelector("#wifi-password");
const bridge = document.querySelector("#wifi-bridge");
const mode = document.querySelector("#wifi-mode");
const help = document.querySelector("#wifi-mode-help");
const save = form.querySelector("button");
const device = document.querySelector("#wifi-device");
const next = document.querySelector("#wifi-next");
const details = {
  id: document.querySelector("#device-id"),
  board: document.querySelector("#device-board"),
  fw: document.querySelector("#device-fw"),
  wifi: document.querySelector("#device-wifi"),
  bridge: document.querySelector("#device-bridge"),
  ip: document.querySelector("#device-ip"),
};
const wifiStates = { unconfigured: "Not configured", connecting: "Connecting", connected: "Connected" };
let session;

function showInfo(info) {
  const id = info.device_id ?? info.device;
  if (typeof id !== "string" || typeof info.board !== "string" || typeof info.fw !== "string" ||
      !Object.hasOwn(wifiStates, info.wifi)) {
    throw new SetupError("The device did not return AgentPebble status. Check that AgentPebble firmware is running.");
  }
  details.id.textContent = id;
  details.board.textContent = info.board;
  details.fw.textContent = info.fw;
  details.wifi.textContent = wifiStates[info.wifi];
  details.ip.textContent = typeof info.ip === "string" && info.ip ? info.ip : "—";
  details.bridge.textContent = info.bridge_connected ? "Connected" : info.enrolled ? "Offline" : "Not paired";
  device.hidden = false;
}

async function finish(current, message, showEnrollment = false) {
  if (current.closing) return;
  current.closing = true;
  current.controller.abort();
  form.hidden = true;
  password.value = "";
  disconnect.hidden = true;
  status.textContent = message;
  try {
    await current.usb?.close();
  } catch {
    status.textContent = "Could not release USB. Unplug and reconnect the device before continuing.";
    showEnrollment = false;
  } finally {
    session = undefined;
    flash.disabled = false;
    connect.disabled = false;
    connect.hidden = false;
    next.hidden = !showEnrollment;
    if (!document.hidden) {
      (showEnrollment ? next.querySelector("a") : connect).focus();
    }
  }
}

function updateMode() {
  const remove = mode.value === "remove";
  const primary = mode.value === "primary";
  bridge.parentElement.hidden = !primary;
  password.parentElement.hidden = remove;
  if (remove) password.value = "";
  save.textContent = primary ? "Save and connect to Wi-Fi" : remove ? "Remove network" : "Save network";
  help.textContent = primary ? "The device tries this network first when it starts."
    : remove ? "Enter the exact name. Removing the last network takes your Pebble offline."
    : "Save a 2.4 GHz phone hotspot alongside home Wi-Fi. Two networks fit. Reusing a name updates its password.";
}

async function connectDevice() {
  const current = { controller: new AbortController() };
  const { signal } = current.controller;
  session = current;
  flash.disabled = true;
  connect.disabled = true;
  device.hidden = true;
  next.hidden = true;
  status.textContent = "Choose your AgentPebble USB port.";
  let port;
  try {
    port = await navigator.serial.requestPort({ filters: [{ usbVendorId: 0x303a }] });
    signal.throwIfAborted();
    status.textContent = "Reading device status…";
    await port.open({ baudRate: 115200, bufferSize: 4096 });
    current.usb = new UsbConsole(port);
    signal.throwIfAborted();
    port.addEventListener("disconnect", stopSession, { signal });
    const info = await current.usb.send(INFO);
    signal.throwIfAborted();
    showInfo(info);
    current.info = info;
    status.textContent = info.wifi === "connected"
      ? "Wi-Fi is already connected. Update it here or disconnect USB to continue."
      : "Enter the network settings for your device.";
    connect.hidden = true;
    disconnect.hidden = false;
    fields.disabled = false;
    bridge.value = typeof info.bridge === "string" && info.bridge ? info.bridge : "auto";
    mode.value = "primary";
    ssid.value = "";
    updateMode();
    form.hidden = false;
    ssid.focus();
  } catch (error) {
    let message = "Could not open or read the USB port. Close any flasher dialog or serial monitor and try again.";
    if (signal.aborted) message = "USB disconnected. Connect the device to continue.";
    else if (!port && error.name === "NotFoundError") message = "No USB port selected. Connect the device to try again.";
    else if (error instanceof SetupError) message = error.message;
    await finish(current, message);
  }
}

async function waitForWifi(current) {
  const deadline = performance.now() + WIFI_TIMEOUT_MS;
  while (performance.now() < deadline) {
    const delay = Math.min(POLL_INTERVAL_MS, deadline - performance.now());
    await new Promise((resolve) => setTimeout(resolve, delay));
    current.controller.signal.throwIfAborted();
    const remaining = deadline - performance.now();
    if (remaining <= 0) break;
    const info = await current.usb.send(INFO, Math.min(remaining, REPLY_TIMEOUT_MS));
    current.controller.signal.throwIfAborted();
    showInfo(info);
    if (info.wifi === "connected") return;
  }
  throw new SetupError("Wi-Fi did not connect within 30 seconds. Check the network name and password, then try again.");
}

async function provisionWifi(event) {
  event.preventDefault();
  const current = session;
  if (!current?.usb || fields.disabled) return;

  let command;
  try {
    command = buildProvisionCommand(ssid.value, password.value, bridge.value, mode.value);
    if (mode.value === "remove" && !window.confirm("Remove this Wi-Fi network from the device?")) return;
  } catch (error) {
    status.textContent = error.message;
    return;
  }

  fields.disabled = true;
  const enrolled = current.info?.enrolled;
  current.info = undefined;
  status.textContent = "Saving Wi-Fi settings over USB…";
  try {
    const reply = current.usb.send(command);
    password.value = "";
    await reply.finally(() => command.fill(0));
    current.controller.signal.throwIfAborted();
    if (mode.value !== "primary") {
      const result = mode.value === "remove" ? "Network removed." : "Network saved.";
      await finish(current, result + " Wi-Fi is restarting. Reconnect to check status.");
      return;
    }
    status.textContent = "Settings saved. Waiting for the device to join Wi-Fi…";
    await waitForWifi(current);
    await finish(current, "Wi-Fi connected. The browser released the USB port.", !enrolled);
  } catch (error) {
    if (current.controller.signal.aborted) return;
    const message = error instanceof SetupError ? error.message : "USB communication failed. Reconnect the device and try again.";
    await finish(current, message);
  }
}

function stopSession() {
  if (!session) return;
  session.controller.abort();
  if (session.usb) {
    void finish(session, "USB disconnected. Connect the device to continue.");
  }
}

if (window.isSecureContext && navigator.serial?.requestPort) {
  status.textContent = "Connect your AgentPebble to read its Wi-Fi status.";
  connect.hidden = false;
  connect.addEventListener("click", connectDevice);
  disconnect.addEventListener("click", () => {
    const connected = session.info?.wifi === "connected";
    void finish(session, connected ? "Wi-Fi is connected. The browser released the USB port." : "USB disconnected.", connected && !session.info?.enrolled);
  });
  mode.addEventListener("change", updateMode);
  form.addEventListener("submit", provisionWifi);
  document.addEventListener("visibilitychange", () => {
    if (document.hidden) stopSession();
  });
  window.addEventListener("pagehide", stopSession);
} else {
  status.textContent = "Web Serial not supported here. Open this page over HTTPS in desktop Chrome or Edge.";
}
