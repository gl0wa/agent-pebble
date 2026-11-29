import type { Progress } from "../src/ui/types.js";

let csrf = "";

export class SessionExpired extends Error {}

async function request(path: string, method = "GET", data?: object | File, token = csrf): Promise<Response> {
  if (method !== "GET" && !token) throw new SessionExpired();
  const headers = new Headers();
  if (method !== "GET") headers.set("X-Pebble-CSRF", token);
  if (data !== undefined) headers.set("Content-Type", data instanceof File ? "application/octet-stream" : "application/json");
  const response = await fetch("/api/" + path, {
    method, headers, body: data instanceof File || data === undefined ? data : JSON.stringify(data),
    credentials: "same-origin", redirect: "error",
  });
  if (response.status === 401) throw new SessionExpired();
  if (!response.ok) {
    const result = await response.json().catch(() => ({})) as { error?: string };
    throw new Error(result.error ?? "The bridge could not complete this request.");
  }
  return response;
}

export async function openSession(): Promise<void> {
  const launch = new URLSearchParams(location.hash.slice(1)).get("token");
  if (launch !== null) history.replaceState(null, "", location.pathname + location.search);
  const response = launch === null ? await request("session") : await request("session/exchange", "POST", undefined, launch);
  csrf = (await response.json() as { csrf: string }).csrf;
}

export async function api<T>(path: string, method = "GET", data?: object | File): Promise<T> {
  return (await request(path, method, data)).json() as Promise<T>;
}

export async function runProgress(path: string, bar: HTMLProgressElement, file?: File): Promise<void> {
  bar.hidden = false;
  bar.removeAttribute("value");
  const response = await request(path, "POST", file);
  if (!response.body) throw new Error("The operation progress stream is unavailable.");
  const reader = response.body.pipeThrough(new TextDecoderStream()).getReader();
  let pending = "";
  try {
    while (true) {
      const { value, done } = await reader.read();
      if (done) break;
      pending += value;
      const lines = pending.split("\n");
      pending = lines.pop() ?? "";
      for (const line of lines) {
        const update = JSON.parse(line) as Progress;
        if ("error" in update) throw new Error(update.error);
        if ("ok" in update) {
          bar.value = 100;
          return;
        }
        bar.value = update.percent;
      }
    }
    throw new Error("The progress stream closed before the bridge confirmed success.");
  } finally {
    await reader.cancel();
  }
}
