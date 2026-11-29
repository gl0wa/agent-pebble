import type { DeviceLog } from "../src/device/server.js";
import type { Crash, Device, Environment, Overview, Settings } from "../src/ui/types.js";
import { api, openSession, runProgress, SessionExpired } from "./client.js";

function byId<T extends HTMLElement = HTMLElement>(id: string): T {
  return document.getElementById(id) as T;
}

function element<K extends keyof HTMLElementTagNameMap>(tag: K, text?: string, className?: string): HTMLElementTagNameMap[K] {
  const node = document.createElement(tag);
  if (text !== undefined) node.textContent = text;
  if (className) node.className = className;
  return node;
}

function button(text: string, className = "secondary"): HTMLButtonElement {
  const node = element("button", text, className);
  node.type = "button";
  return node;
}

function control<T extends HTMLInputElement | HTMLSelectElement>(form: HTMLFormElement, name: string): T {
  return form.elements.namedItem(name) as T;
}

function label(text: string, input: HTMLElement, className?: string) {
  const node = element("label", undefined, className);
  node.append(input, document.createTextNode(text));
  return node;
}

function showRows(id: string, rows: HTMLElement[], empty: string) {
  byId(id).replaceChildren(...(rows.length ? rows : [element("p", empty)]));
}

function statusPill(online: boolean, active = "Online", inactive = "Offline") {
  return element("span", online ? active : inactive, online ? "pill online" : "pill");
}

function present(value: boolean | undefined): string {
  return value ? "present" : "absent";
}

const display = byId<HTMLFormElement>("display-form");
const preset = byId<HTMLSelectElement>("preset");
const importButton = byId<HTMLButtonElement>("import-button");
const logDevice = byId<HTMLSelectElement>("log-device");
const logState = byId("log-state");
const logStop = byId<HTMLButtonElement>("log-stop");
const logFollow = byId<HTMLButtonElement>("log-follow");
const logOutput = byId("log-output");
let snapshot: Overview;
let settings: Settings;
let poll: number | undefined;
let noticeTimer: number | undefined;
let events: EventSource | undefined;
let deviceSignature = "";
let environmentSignature = "";
let adapterSignature = "";
let settingsUpdate: Promise<unknown> = Promise.resolve();

const profiles: Record<string, Partial<Settings["device"]>> = {
  desk: { dim_s: 300, off_s: 1800, brightness: 80, volume: 60, ambient: false, sound: true, pickup_wake: true },
  night: { dim_s: 30, off_s: 120, brightness: 20, volume: 10, ambient: false, sound: false,
    pickup_wake: false, quiet_start: "22:00", quiet_end: "07:00" },
  battery: { dim_s: 30, off_s: 60, brightness: 40, volume: 35, ambient: false, sound: true, pickup_wake: true },
};

function notice(text: string, error = false): void {
  const node = byId("notice");
  node.textContent = text;
  node.classList.toggle("error", error);
  node.hidden = !text;
  window.clearTimeout(noticeTimer);
  if (text) noticeTimer = window.setTimeout(() => { node.hidden = true; }, error ? 12_000 : 7000);
}

function signOut(message: string): void {
  window.clearInterval(poll);
  stopLogs("");
  byId("app").hidden = true;
  const auth = byId("auth");
  auth.textContent = message;
  auth.hidden = false;
}

function reportError(error: unknown, target?: HTMLElement): void {
  if (error instanceof SessionExpired) {
    signOut("This session expired. Restart pebble ui and open the new settings URL.");
    return;
  }
  const message = error instanceof Error ? error.message : "The bridge could not complete this request.";
  if (target) target.textContent = message;
  else notice(message, true);
}

function busy(node: HTMLButtonElement | HTMLInputElement | HTMLSelectElement, work: () => Promise<unknown>, target?: HTMLElement): void {
  node.disabled = true;
  void work().catch((error: unknown) => reportError(error, target)).finally(() => {
    node.disabled = false;
    if (node === importButton) node.disabled = !settings.linkedImport;
  });
}

function confirm(title: string, detail: string, action: string): Promise<boolean> {
  const dialog = byId<HTMLDialogElement>("confirmation");
  byId("confirm-title").textContent = title;
  byId("confirm-detail").textContent = detail;
  byId("confirm-action").textContent = action;
  dialog.returnValue = "";
  dialog.showModal();
  return new Promise((resolve) => dialog.addEventListener("close", () => resolve(dialog.returnValue === "confirm"), { once: true }));
}

function updateDisplay(patch: Partial<Settings["device"]>): void {
  for (const [key, value] of Object.entries(patch)) {
    const input = control<HTMLInputElement>(display, key);
    if (typeof value === "boolean") input.checked = value;
    else input.value = String(value);
  }
}

function connectToggle(id: string, change: (enabled: boolean) => Promise<unknown>) {
  const input = byId<HTMLInputElement>(id);
  input.addEventListener("change", () => toggle(input, change));
}

function toggle(input: HTMLInputElement, action: (enabled: boolean) => Promise<unknown>) {
  const checked = input.checked;
  busy(input, async () => {
    try { await action(checked); }
    catch (error) { input.checked = !checked; throw error; }
  });
}

function renderSettings(next: Settings, includeDisplay = false): void {
  settings = next;
  if (includeDisplay) updateDisplay(next.device);
  byId<HTMLInputElement>("respond-enabled").checked = next.respond;
  byId<HTMLInputElement>("voice-enabled").checked = next.voice.enabled;
  byId<HTMLInputElement>("linked-enabled").checked = next.linkedImport;
  importButton.disabled = !next.linkedImport;
  byId<HTMLSelectElement>("codex-quota").value = next.codexAppServer === null ? "auto" : next.codexAppServer ? "on" : "off";
  byId("codex-state").textContent = next.codexAvailable ? "Codex executable found." : "Codex executable unavailable.";
  byId("key-state").textContent = "Local signing key " + present(next.signingKey) + ".";
  byId("model-state").textContent = next.voice.ready ? `Model ${next.voice.model} is ready.` :
    next.voice.whisperInstalled ? `Model ${next.voice.model} needs setup.` :
      "Install whisper-cli on the bridge host before setting up the model.";
  byId<HTMLButtonElement>("voice-setup").disabled = !next.voice.whisperInstalled;
  const signature = JSON.stringify(next.adapters);
  if (signature !== adapterSignature) {
    adapterSignature = signature;
    renderAdapters(next.adapters);
  }
}

function patchSettings(patch: object, includeDisplay = false): Promise<void> {
  const work = settingsUpdate.catch(() => {}).then(async () => {
    renderSettings(await api<Settings>("settings", "PUT", patch), includeDisplay);
  });
  settingsUpdate = work;
  return work;
}

function renderAdapters(adapters: Settings["adapters"]) {
  const rows = (["claude", "codex"] as const).map((provider) => {
    const name = provider === "claude" ? "Claude Code" : "Codex CLI";
    const data = adapters[provider];
    const row = element("div", undefined, "row");
    const summary = element("div");
    const check = element("input");
    check.type = "checkbox";
    check.checked = data.enabled;
    check.addEventListener("change", () => toggle(check, async (value) => {
      await patchSettings({ adapters: { [provider]: value } });
      await refresh();
      notice(`${name} adapter ${value ? "enabled" : "disabled"}.`);
    }));
    summary.append(element("strong", name), element("p", data.hooks === "installed" ? "Hooks installed for this bridge." :
      data.hooks === "absent" ? "Hooks absent." : "Hook status unavailable or configured for a different bridge."));
    const installed = data.hooks === "installed";
    const action = button(installed ? "Remove hooks" : "Install hooks");
    action.addEventListener("click", () => busy(action, async () => {
      if (!await confirm(`${installed ? "Remove" : "Install"} ${name} hooks?`,
        `This edits your global ${name} settings on the bridge host.`, action.textContent ?? "Continue")) return;
      renderSettings(await api<Settings>(`hooks/${provider}`, "PUT", { installed: !installed, confirmed: true }));
      notice(`${name} hooks ${installed ? "removed" : "installed"}.`);
    }));
    row.append(summary, label(`Enable ${name} adapter`, check, "check"), action);
    return row;
  });
  byId("adapter-list").replaceChildren(...rows);
}

function when(timestamp?: number, seconds = false): string {
  if (!timestamp) return "—";
  const date = new Date(timestamp * (seconds ? 1000 : 1));
  return Number.isNaN(date.getTime()) ? "—" : date.toLocaleString();
}

function titleRow(name: string, online: boolean, active?: string, inactive?: string) {
  const row = element("div", undefined, "row");
  row.append(element("strong", name), statusPill(online, active, inactive));
  return row;
}

function renderOverview(next: Overview): void {
  const bridge = byId("bridge-state");
  bridge.textContent = next.online ? "Bridge running" : "Bridge offline";
  bridge.classList.toggle("online", next.online);
  showRows("overview-envs", next.environments.map(({ name, online }) => titleRow(name, online)), "No environments configured.");
  showRows("quotas", next.quotas.map((quota) => {
    const box = element("div");
    const header = element("div", undefined, "row");
    header.append(element("strong", quota.label), element("span",
      quota.status === "ok" ? "Current" : quota.status === "stale" ? "Stale" : "Unavailable", "muted"));
    box.append(header);
    for (const window of quota.windows) {
      const row = element("div", undefined, "quota-line");
      const meter = element("progress");
      meter.max = 100;
      meter.value = window.used;
      meter.setAttribute("aria-label", `${quota.label} ${window.label} used`);
      row.append(element("span", window.label), meter, element("span", `${window.used}%`));
      if (window.resets) row.title = "Resets " + when(window.resets, true);
      box.append(row);
    }
    return box;
  }), "No quota samples available.");
  showRows("telemetry", next.devices.map((device) => {
    const row = element("div");
    row.append(titleRow(device.label ?? device.id, device.connected, "Connected", "Disconnected"));
    const metrics = element("div", undefined, "metrics");
    for (const text of [
      `Firmware ${device.fw ?? "—"}`,
      `Battery ${device.battery === undefined ? "—" : `${device.battery}%${device.charging ? " · charging" : ""}`}`,
      `RSSI ${device.rssi === undefined ? "—" : `${device.rssi} dBm`}`,
      `Last seen ${when(device.lastSeen)}`,
    ]) metrics.append(element("span", text));
    row.append(metrics);
    return row;
  }), "No registered devices. USB enrollment is available in Devices.");
}

function renderDevice(device: Device): HTMLElement {
  const card = element("article", undefined, "panel");
  const name = device.label ?? device.id;
  card.append(element("h3", name));
  card.append(element("p", [device.board, device.id].filter(Boolean).join(" · "), "muted"));
  card.append(element("p", device.legacy ? `Legacy bearer ${present(device.legacyToken)}. Re-enroll over USB to use signed management and grant controls.` :
    `Link key ${present(device.linkKey)} · Management key ${present(device.adminKey)}`));
  if (!device.legacy) {
    const rename = element("form", undefined, "toolbar");
    const input = element("input");
    input.required = true;
    input.maxLength = 64;
    input.value = name;
    input.setAttribute("aria-label", `New label for ${name}`);
    const save = button("Save label");
    save.type = "submit";
    rename.append(input, save);
    rename.addEventListener("submit", (event) => {
      event.preventDefault();
      busy(save, async () => {
        await api(`devices/${device.id}/label`, "PUT", { label: input.value });
        await refresh();
        notice("Device label saved.");
      });
    });
    card.append(rename);
    card.append(element("p", "Only grant these permissions to a device you trust. Respond can approve or answer in T3. Voice can send replies and start work with an operate credential.", "warning"));
    const grants = element("div", undefined, "checks");
    for (const [grant, text] of [["respond", "Respond grant"], ["voice", "Voice grant"]] as const) {
      const input = element("input");
      input.type = "checkbox";
      input.checked = device.grants.includes(grant);
      input.dataset.grant = grant;
      input.addEventListener("change", () => toggle(input, async (enabled) => {
        await api(`devices/${device.id}/grants`, "PUT", { grant, enabled });
        await refresh();
        notice(`${text} ${enabled ? "enabled" : "removed"}.`);
      }));
      grants.append(label(text, input));
    }
    card.append(grants);
    card.append(otaForm(device, name));
  }
  const remove = button("Revoke device", "danger");
  remove.addEventListener("click", () => busy(remove, async () => {
    if (!await confirm(`Revoke ${name}?`, "The bridge will reject this device. It must be enrolled over USB to reconnect.", "Revoke device")) return;
    await api(`devices/${device.id}`, "DELETE");
    await refresh();
    notice("Device revoked.");
  }));
  card.append(remove);
  card.dataset.device = device.id;
  return card;
}

function otaForm(device: Device, name: string): HTMLDetailsElement {
  const details = element("details");
  details.append(element("summary", "Firmware update"));
  const form = element("form");
  const file = element("input");
  file.type = "file";
  file.accept = ".bin,application/octet-stream";
  file.required = true;
  file.setAttribute("aria-label", `Signed firmware binary for ${name}`);
  const action = button("Upload signed firmware");
  action.type = "submit";
  const bar = element("progress");
  bar.max = 100;
  bar.hidden = true;
  bar.setAttribute("aria-label", "Firmware upload progress");
  const status = element("p");
  status.setAttribute("role", "status");
  const tools = element("div", undefined, "operation");
  tools.append(action, bar);
  form.append(file, tools, status);
  form.addEventListener("submit", (event) => {
    event.preventDefault();
    const firmware = file.files?.[0];
    if (!firmware) return;
    busy(action, async () => {
      if (!await confirm(`Update firmware on ${name}?`,
        "Choose a signed binary for this device’s board. The device will reboot if it accepts the update.", "Upload firmware")) return;
      status.textContent = "Uploading to the bridge, then sending to the device…";
      await runProgress(`devices/${device.id}/ota`, bar, firmware);
      status.textContent = "Device accepted the image and is rebooting.";
      file.value = "";
    }, status);
  });
  details.append(form);
  return details;
}

function renderEnvironment(env: Environment): HTMLElement {
  const card = element("article", undefined, "panel");
  const row = titleRow(env.name, env.online);
  const status = row.lastElementChild as HTMLElement;
  status.dataset.envStatus = env.id;
  card.append(row);
  const kind = env.origin ?? (env.kind === "t3" ? "Local T3 discovery" : env.kind);
  card.append(element("p", `${env.id} · ${kind}`));
  if (!env.configured) return card;
  card.append(element("p", `Read credential ${present(env.readCredential)} · Operate credential ${present(env.operateCredential)}`));
  const remove = button("Remove environment", "danger");
  remove.addEventListener("click", () => busy(remove, async () => {
    if (!await confirm(`Remove ${env.name}?`, "The bridge will disconnect this environment. You can revoke its T3 sessions in Sharing & access.", "Remove environment")) return;
    await api(`environments/${encodeURIComponent(env.id)}`, "DELETE");
    await refresh();
    notice("Environment removed.");
  }));
  card.append(remove);
  return card;
}

async function refresh(): Promise<void> {
  const next = await api<Overview>("overview");
  snapshot = next;
  renderOverview(next);
  const deviceKey = JSON.stringify(next.devices.map(({ id, label, board, legacy }) => ({ id, label, board, legacy })));
  if (deviceKey !== deviceSignature) {
    deviceSignature = deviceKey;
    showRows("device-list", next.devices.map(renderDevice), "No registered devices.");
    const previous = logDevice.value;
    logDevice.replaceChildren(new Option(next.devices.length ? "Select a device" : "No registered devices", ""),
      ...next.devices.map(({ id, label }) => new Option(label ?? id, id)));
    logDevice.value = next.devices.some(({ id }) => id === previous) ? previous : "";
    if (!logDevice.value && events) stopLogs("The selected device is no longer available.");
  }
  for (const card of byId("device-list").querySelectorAll<HTMLElement>("[data-device]")) {
    const device = next.devices.find(({ id }) => id === card.dataset.device);
    for (const input of card.querySelectorAll<HTMLInputElement>("input[data-grant]")) {
      if (!input.disabled) input.checked = device?.grants.some((grant) => grant === input.dataset.grant) ?? false;
    }
  }
  const envKey = JSON.stringify(next.environments.map(({ online: _online, ...info }) => info));
  if (envKey !== environmentSignature) {
    environmentSignature = envKey;
    showRows("environment-list", next.environments.map(renderEnvironment), "No environments configured.");
  }
  for (const status of byId("environment-list").querySelectorAll<HTMLElement>("[data-env-status]")) {
    const online = next.environments.some((env) => env.id === status.dataset.envStatus && env.online);
    status.textContent = online ? "Online" : "Offline";
    status.classList.toggle("online", online);
  }
  logFollow.disabled = !next.online || !next.devices.length;
  if (!next.online && !events) logState.textContent = "Start the bridge to follow logs.";
  else if (next.online && !events) logState.textContent = "";
}

function stopLogs(message: string): void {
  events?.close();
  events = undefined;
  logState.textContent = message;
  logStop.disabled = true;
}

function startLogs(form: HTMLFormElement) {
  if (!logDevice.value || !snapshot.online) return;
  stopLogs("Connecting…");
  logOutput.textContent = "";
  logStop.disabled = false;
  const params = new URLSearchParams({ device: logDevice.value, level: control(form, "level").value });
  const tag = control(form, "tag").value;
  if (tag) params.set("tag", tag);
  const stream = new EventSource("/api/logs?" + params);
  events = stream;
  const lines: string[] = [];
  stream.addEventListener("open", () => {
    lines.length = 0;
    logOutput.textContent = "";
    logState.textContent = "Following device logs.";
  });
  stream.addEventListener("message", (event: MessageEvent<string>) => {
    const line = JSON.parse(event.data) as DeviceLog;
    const follow = logOutput.scrollHeight - logOutput.clientHeight - logOutput.scrollTop < 24;
    lines.push(`${when(line.at, true)}  ${line.lvl}  ${line.tag}  ${line.msg}`);
    if (lines.length > 512) lines.shift();
    logOutput.textContent = lines.join("\n");
    if (follow) logOutput.scrollTop = logOutput.scrollHeight;
  });
  stream.addEventListener("error", () => {
    if (events !== stream) return;
    if (stream.readyState === EventSource.CLOSED) stopLogs("Unable to follow this device. Check the bridge and filters.");
    else logState.textContent = "Log stream interrupted. Reconnecting…";
  });
}

function renderCrash(crash: Crash): HTMLElement {
  const row = element("details");
  row.append(element("summary", `${crash.reason || "Crash"} · ${crash.fw || "Version unknown"} · ${when(crash.at, true)}`));
  row.append(element("p", [crash.device, crash.task].filter(Boolean).join(" · ")));
  row.append(element("pre", [crash.pc, ...crash.bt].filter(Boolean).join("\n") || "No backtrace addresses."));
  const file = element("input");
  file.type = "file";
  file.accept = ".elf,application/octet-stream";
  const field = element("label", "ELF from this firmware build");
  field.append(file);
  const action = button("Decode backtrace");
  const output = element("pre");
  output.hidden = true;
  output.setAttribute("role", "status");
  action.addEventListener("click", () => busy(action, async () => {
    output.hidden = false;
    const selected = file.files?.[0];
    if (!selected) throw new Error("Select the matching ELF first.");
    output.textContent = "Decoding…";
    const result = await api<{ decoded: string }>(`crashes/${crash.id}/decode`, "POST", selected);
    output.textContent = result.decoded || "No addresses to decode.";
  }, output));
  const controls = element("div", undefined, "toolbar");
  controls.append(field, action);
  row.append(controls, output);
  return row;
}

async function refreshCrashes(): Promise<void> {
  const crashes = await api<Crash[]>("crashes");
  showRows("crash-list", crashes.map(renderCrash), "No crash reports recorded.");
}

function wireForms(): void {
  preset.addEventListener("change", () => {
    const profile = profiles[preset.value];
    if (profile) updateDisplay(profile);
  });
  display.addEventListener("input", (event) => {
    if (event.target !== preset) preset.value = "";
  });
  display.addEventListener("submit", (event) => {
    event.preventDefault();
    busy(display.querySelector("button")!, async () => {
      const device = Object.fromEntries([...display.querySelectorAll("input")].map((input) =>
        [input.name, input.type === "checkbox" ? input.checked : input.type === "number" ? input.valueAsNumber : input.value]));
      await patchSettings({ device }, true);
      notice("Display and sound settings saved.");
    });
  });
  connectToggle("respond-enabled", (enabled) => patchSettings({ respond: enabled }));
  connectToggle("voice-enabled", (enabled) => patchSettings({ voice: enabled }));
  connectToggle("linked-enabled", (enabled) => patchSettings({ adapters: { t3Linked: enabled } }));
  const quota = byId<HTMLSelectElement>("codex-quota");
  quota.addEventListener("change", () => busy(quota, async () => {
    try { await patchSettings({ codexAppServer: quota.value === "auto" ? null : quota.value === "on" }); }
    catch (error) { renderSettings(settings); throw error; }
  }));
  const voice = byId<HTMLButtonElement>("voice-setup");
  const voiceResult = byId("voice-result");
  voice.addEventListener("click", () => busy(voice, async () => {
    voiceResult.textContent = "Downloading and verifying the model…";
    await runProgress("voice/setup", byId<HTMLProgressElement>("voice-progress"));
    renderSettings(await api<Settings>("settings"));
    voiceResult.textContent = "Model verified.";
  }, voiceResult));

  const pair = byId<HTMLFormElement>("pair-form");
  pair.addEventListener("submit", (event) => {
    event.preventDefault();
    busy(pair.querySelector("button")!, async () => {
      const data = Object.fromEntries(new FormData(pair));
      if (!data.name) delete data.name;
      control<HTMLInputElement>(pair, "code").value = "";
      await api("environments/pair", "POST", data);
      pair.reset();
      await refresh();
      notice("T3 environment paired.");
    });
  });
  const linked = byId<HTMLFormElement>("import-form");
  linked.addEventListener("submit", (event) => {
    event.preventDefault();
    busy(importButton, async () => {
      if (!await confirm("Reuse full-access T3 links?", "The bridge uses your local T3 links to pair remote environments with scoped credentials.", "Import linked environments")) return;
      notice("Importing linked T3 environments…");
      const result = await api<{ imported: number; skipped: number; failed: number; operateFailed: number }>("environments/import-linked",
        "POST", { confirmed: true, operate: control<HTMLInputElement>(linked, "operate").checked });
      await refresh();
      notice(`Imported ${result.imported}, skipped ${result.skipped}, failed ${result.failed}. Operate pairing failures ${result.operateFailed}.`,
        Boolean(result.failed || result.operateFailed));
    });
  });
  const logs = byId<HTMLFormElement>("log-form");
  logs.addEventListener("submit", (event) => { event.preventDefault(); startLogs(logs); });
  logStop.addEventListener("click", () => stopLogs("Log tail stopped."));
  const crashes = byId<HTMLButtonElement>("refresh-crashes");
  crashes.addEventListener("click", () => busy(crashes, refreshCrashes));
}

function selectNav(): void {
  const hash = location.hash || "#overview";
  for (const link of document.querySelectorAll<HTMLAnchorElement>("nav a")) {
    if (link.hash === hash) link.setAttribute("aria-current", "location");
    else link.removeAttribute("aria-current");
  }
}

async function boot(): Promise<void> {
  await openSession();
  wireForms();
  renderSettings(await api<Settings>("settings"), true);
  await refresh();
  byId("auth").hidden = true;
  byId("app").hidden = false;
  selectNav();
  window.addEventListener("hashchange", selectNav);
  void refreshCrashes().catch(reportError);
  poll = window.setInterval(() => void refresh().catch(reportError), 5000);
}

void boot().catch((error: unknown) => {
  if (error instanceof SessionExpired) signOut("Open the settings link from pebble ui to start a session.");
  else signOut(error instanceof Error ? error.message : "Could not open settings.");
});
