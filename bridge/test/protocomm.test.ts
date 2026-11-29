import { createPrivateKey } from "node:crypto";
import { describe, expect, it, vi } from "vitest";
import { establishSecurity1, wifiCommand, wifiResponse } from "../src/cli/protocomm.js";

const hex = (value: string) => Buffer.from(value, "hex");

// Generated offline with ESP-IDF's esp_prov Security1 client and generated protobufs,
// using the RFC 7748 §6.1 keys, IV 00..0f, and a synthetic PIN with leading zeros.
const privateKey = createPrivateKey({
  key: hex("302e020100300506032b656e0422042077076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a"),
  type: "pkcs8", format: "der",
});
const command0 = "10015a25a201220a208520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a";
const response0 = "10015a390801aa01341220de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f1a10000102030405060708090a0b0c0d0e0f";
const command1 = "10015a270802b201221220a2cd7f15df2df32930e21839bd52b18e11fbe9a00a1349194dc525189f3e9e24";
const response1 = "10015a270803ba01221a200c7c5e68cdc935a0aefe418799e1d56d343c5a0cdf59815939f0386ab75e1565";

describe("Espressif Security 1", () => {
  it("matches the handshake and a single CTR stream across both directions and endpoints", async () => {
    const exchange = vi.fn().mockResolvedValueOnce(hex(response0)).mockResolvedValueOnce(hex(response1));
    const crypt = await establishSecurity1(exchange, "001234", privateKey);
    expect(exchange.mock.calls).toEqual([[hex(command0)], [hex(command1)]]);
    expect(crypt(Buffer.from('{"bridge":"auto"}'))).toEqual(hex("97c38e17b4f99b204f706176b22b032acb"));
    expect(crypt(hex("e8d1ab1b04de0d3a958f9c"))).toEqual(Buffer.from('{"ok":true}'));
    expect(crypt(wifiCommand(2, "Café", "example-pass"))).toEqual(hex("4a09537d96fb82fae90eaedae47ac072b4637d82ec44cb609d"));
  });

  it("rejects a proof made with a different PIN", async () => {
    const exchange = vi.fn().mockResolvedValueOnce(hex(response0)).mockResolvedValueOnce(hex(response1));
    await expect(establishSecurity1(exchange, "001235", privateKey)).rejects.toThrow("proof verification");
  });

  it("rejects a nonzero handshake status before using the supplied key", async () => {
    const exchange = vi.fn().mockResolvedValue(hex("10015a070801aa01020806"));
    await expect(establishSecurity1(exchange, "001234", privateKey)).rejects.toThrow("rejected the Security 1 handshake");
    expect(exchange).toHaveBeenCalledTimes(1);
  });
});

describe("Wi-Fi provisioning protobuf", () => {
  it("matches ESP-IDF's generated wire format for UTF-8 and open networks", () => {
    expect(wifiCommand(2, "Café", "example-pass")).toEqual(hex("080262150a05436166c3a9120c6578616d706c652d70617373"));
    expect(wifiCommand(2, "open")).toEqual(hex("080262060a046f70656e"));
    expect(wifiCommand(4)).toEqual(hex("08047200"));
    expect(wifiCommand(0)).toEqual(hex("5200"));
  });

  it("reads omitted proto3 defaults, Wi-Fi progress and explicit failures", () => {
    expect(wifiResponse(2, hex("08036a00"))).toEqual({ connected: false });
    expect(wifiResponse(0, hex("08015a021001"))).toEqual({ connected: false });
    expect(wifiResponse(0, hex("08015a165a140a093139322e302e322e341a05436166c3a92801")))
      .toEqual({ connected: true, host: "192.0.2.4" });
    expect(() => wifiResponse(0, hex("08015a0410035000"))).toThrow("authenticate to Wi-Fi");
    expect(() => wifiResponse(0, hex("08015a0410035001"))).toThrow("find the Wi-Fi network");
    expect(() => wifiResponse(2, hex("08036a020804"))).toThrow("set Wi-Fi credentials");
  });

  it("rejects truncated data and a reply for a different Wi-Fi command", () => {
    expect(() => wifiResponse(0, hex("08015a03"))).toThrow("Invalid provisioning protobuf");
    expect(() => wifiResponse(4, hex("08036a00"))).toThrow("Invalid provisioning protobuf");
  });
});
