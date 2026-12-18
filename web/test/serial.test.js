import assert from "node:assert/strict";
import { test } from "node:test";
import { buildProvisionCommand, ConsoleLines, parseReply } from "../serial.js";

const encoder = new TextEncoder();
const decoder = new TextDecoder();
const readSettings = (command) => JSON.parse(decoder.decode(command).slice("pebble.provision ".length));

test("formats one JSON command line with escaped settings", () => {
  const hybrid = "auto+bridge.example:443";
  assert.equal(readSettings(buildProvisionCommand("Test", "", hybrid)).bridge, hybrid);
  const name = 'Test "network"';
  const password = "sample\\pass\nword";
  const command = buildProvisionCommand(name, password, " [fd00::1]:8787 ");
  assert.equal(decoder.decode(command).split("\n").length, 2);
  assert.deepEqual(readSettings(command), { wifi_ssid: name, wifi_pass: password, bridge: "[fd00::1]:8787" });
  assert.deepEqual(readSettings(buildProvisionCommand("Test", "", " ")), {
    wifi_ssid: "Test", wifi_pass: "", bridge: "auto",
  });
});

test("validates field byte lengths, address, and the full escaped command size", () => {
  assert.doesNotThrow(() => buildProvisionCommand("é".repeat(16), "p".repeat(63)));
  assert.throws(() => buildProvisionCommand("é".repeat(17), ""), /32 UTF-8 bytes/);
  assert.throws(() => buildProvisionCommand("", ""), /1 to 32/);
  assert.throws(() => buildProvisionCommand("Test", "é".repeat(32)), /63 UTF-8 bytes/);
  assert.throws(() => buildProvisionCommand("Test", "p\0q"), /Wi-Fi password/);
  for (const bridge of ["host:0", "host:65536", "https://host:8787", "a".repeat(60) + ":8787"]) {
    assert.throws(() => buildProvisionCommand("Test", "", bridge), /host:port/);
  }
  const command = buildProvisionCommand("\x01".repeat(32), "\x01".repeat(42) + '"', "aaa:1");
  assert.equal(command.length, 512);
  assert.throws(
    () => buildProvisionCommand("\x01".repeat(32), "\x01".repeat(42) + '"', "aaaa:1"),
    /512-byte USB command limit/,
  );
});

test("reads complete replies across chunks with interleaved logs and split UTF-8", () => {
  const parser = new ConsoleLines();
  const data = encoder.encode('I (123) log: PEBBLE_ERR ignored\r\nPEBBLE_OK {"device":"testé"}\r\n');
  const split = data.indexOf(0xc3) + 1;
  assert.deepEqual(parser.push(data.slice(0, split)).map(parseReply), [undefined]);
  assert.deepEqual(parser.push(data.slice(split)).map(parseReply), [{ device: "testé" }]);
});

test("discards oversized log lines without treating their tail as a reply", () => {
  const parser = new ConsoleLines();
  assert.deepEqual(parser.push(encoder.encode("x".repeat(8193))), []);
  assert.deepEqual(parser.push(encoder.encode('PEBBLE_OK {"ignored":true}\nPEBBLE_OK {}\n')).map(parseReply), [{}]);
});

test("rejects firmware errors and malformed acknowledgements without exposing their contents", () => {
  assert.throws(() => parseReply("PEBBLE_ERR example detail"), { message: "The device rejected the USB command." });
  for (const payload of ["{broken", "null", "[]", '"example"']) {
    assert.throws(() => parseReply("PEBBLE_OK " + payload), { message: "The device sent an invalid USB response." });
  }
});

test("finds a reply appended to a partial log line", () => {
  assert.deepEqual(parseReply('E (12) esp-tls: connect error: ConnectioPEBBLE_OK {"device":"pebble-a1b2"}'), { device: "pebble-a1b2" });
  assert.equal(parseReply("W (5) wifi: retryPEBBLE_ERR busy"), undefined);
  assert.equal(parseReply("I (7) app: plain log line"), undefined);
});

test("profile changes leave the bridge alone and removal sends no password", () => {
  for (const action of ["add", "remove"]) {
    const line = decoder.decode(buildProvisionCommand("Travel", "example", "auto", action));
    assert.equal(line, "pebble.wifi " + JSON.stringify({
      action, wifi_ssid: "Travel", ...(action === "add" ? { wifi_pass: "example" } : {}),
    }) + "\n");
  }
});
