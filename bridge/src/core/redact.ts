import { truncate } from "./limits.js";

export function redact(text: string): string {
  return text
    .replace(/[a-z][a-z0-9+.-]*:\/\/[^\s/]*@[^\s"'<>]+/giu, "[redacted-url]")
    .replace(/(["'])(?:(?:\/(?:Users|home)\/|[a-z]:[\\/]Users[\\/])[^"'\r\n]+|\/root(?:\/[^"'\r\n]*)?)\1/giu, "$1[redacted-path]$1")
    .replace(/(?:\/(?:Users|home)\/|[a-z]:[\\/]Users[\\/])(?:\\[ \t]|[^\s"'<>;,])+|\/root(?:\/(?:\\[ \t]|[^\s"'<>;,])*)?(?=$|[\s"'<>;,])/giu, "[redacted-path]")
    .replace(/[a-z0-9.!#$%&'*+/=?^_`{|}~-]+@[a-z0-9-]+(?:\.[a-z0-9-]+)+/giu, "[redacted-email]")
    .replace(/-----BEGIN [A-Z ]*PRIVATE KEY-----[\s\S]*/gu, "[redacted-key]")
    .replace(/\b(?:bearer|basic)\s+[^\s"'<>]+/giu, "[redacted-auth]")
    .replace(/((?:\b[\w-]*(?:token|secret|pass(?:word|wd)?|(?:api|access|private)[_-]?key|credentials?)\b["']?\s*[=:]\s*|--[\w-]*(?:token|secret|password|key)\s+))(?:"[^"]*"|'[^']*'|[^\s;,&]+)/giu, "$1[redacted]")
    .replace(/\b(?:sk-[a-z0-9_-]{12,}|(?:gh[pousr]_|github_pat_|xox[baprs]-|AIza)[a-z0-9_-]{12,}|(?:AKIA|ASIA)[A-Z0-9]{16}|[a-f0-9]{32,}|eyJ[a-z0-9_-]+\.[a-z0-9_-]+\.[a-z0-9_-]+)\b/giu, "[redacted-key]")
    .replace(/[\x00-\x1f\x7f-\x9f]/gu, " ");
}

export function redactedSummary(text: string): string { return truncate(redact(text), 96); }
