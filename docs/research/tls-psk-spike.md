# Spike: WSS with TLS-PSK on the device

Status: spike result, November 2026. Answers decision R2 in [security-design.md](../security-design.md) and
recommendation 2 of the [design review](../reviews/2026-11-security-design-review.md).

**Result: GO.** A `wss://` connection authenticated with TLS-PSK fits on the Waveshare ESP32-S3 AMOLED
(ESP-IDF 5.5.2, mbedTLS 3.6.5, esp_websocket_client 1.8.0). Both TLS 1.2 `ECDHE-PSK-CHACHA20-POLY1305`
and TLS 1.3 PSK with ECDHE (`psk_dhe_ke`, `TLS_CHACHA20_POLY1305_SHA256`) work against a Node server.
The lowest internal free heap was **23.5 KB** across the handshake, reconnects, 4 KB state frames every
second, a 10 s voice upload and a concurrent OTA upload. The largest free internal block never fell below
**22.5 KB**, and there were **no allocation failures** (internal or PSRAM). The go threshold was about 12 KB.
TLS costs almost no internal RAM because mbedTLS allocates everything in PSRAM. The plain `ws://`
baseline on the same image reached the same floor.

Recommendation: ship **TLS 1.2 `ECDHE-PSK-CHACHA20-POLY1305`** as the single fixed v2 policy. TLS 1.3
works, but it needs an mbedTLS workaround, has less stack headroom, and Node cannot turn off its TLS 1.3
session tickets (details below). Keep TLS 1.3 as a later, compatible upgrade.

## Setup

- **Device:** the committed firmware (0.2.0 plus voice), copied to a scratch tree. The only changes were
  the `wss` transport and instrumentation. The scratch client used wss + PSK only for two test ports
  (TLS 1.2 and TLS 1.3), and plain `ws://` for every other port, so the same image also produced the
  baseline. The image was flashed over Wi-Fi OTA only, then the device was restored to the committed
  firmware with `bridge=auto`.
- **Test identity:** a random 16-byte device id (hex) and a random 32-byte PSK. They were kept outside
  the repo and compiled only into the scratch image.
- **Instrumentation** (scratch only): a 5 ms sampler task (priority 7) tracks the minimum
  `heap_caps_get_free_size` and `heap_caps_get_largest_free_block` (`MALLOC_CAP_INTERNAL`).
  `heap_caps_monitor_local_minimum_free_size_start/stop` gives an exact windowed minimum free size.
  `heap_caps_register_failed_alloc_callback` counts allocation failures. The image also recorded the
  handshake time (from `esp_websocket_client_start` to `WEBSOCKET_EVENT_CONNECTED`, so TCP, TLS and the
  WS upgrade together) and the WS task's stack high-water mark. An authenticated debug endpoint reset
  the window. The sampler task itself costs about 2.4 KB of internal RAM, so production numbers are
  that much better.
- **Server:** a throwaway Node WSS server: `tls.createServer` with `pskCallback`, plus `ws`
  (`noServer`) fed by an `http.Server` that receives the TLS socket through `emit('connection')` and
  upgrades on `'upgrade'`. It sends `hello` (voice capable), `ping` every 15 s and a 4.2 KB `state`
  every second, and it counts binary frames. It ran on **Node 26.13 / OpenSSL 4.1.0**. Node 22
  (OpenSSL 3.x) has the same PSK API but was **not tested**.
- **Scenarios per transport:** 3 forced reconnects (the server terminates the socket); 30 s steady
  state plus `/bench`; a 10 s push-to-talk (`/debug/ptt`, 16 kHz PCM16 = 32 KB/s upstream); `/bench`
  while push-to-talk is held; push-to-talk plus a concurrent `POST /ota` of the 2.1 MB image, aborted
  after 8 s (about 75 % uploaded, into the inactive slot). A separate check ran 6 back-to-back
  reconnects to look for leaks.

## Results

Internal RAM in KB, from the spike image (including the ~2.4 KB instrumentation task). Each "min" value is
the windowed minimum for that phase.

| | plain `ws://` | TLS 1.2 ECDHE-PSK | TLS 1.3 PSK-ECDHE |
|---|---|---|---|
| Negotiated | n/a | TLSv1.2 `ECDHE-PSK-CHACHA20-POLY1305`, not resumed | TLSv1.3 `TLS_CHACHA20_POLY1305_SHA256`, `psk_dhe_ke` |
| Free, steady (connected) | 28.6–29.2 | 27.4–31.3 | 31.7 |
| Min free, reconnect window | 23.9 | 27.8 | 27.8 |
| Min free, steady 30 s | 23.8 | 27.8 | 27.8 |
| Min free, voice 10 s | 23.8 | 23.7 | 23.7 |
| Min free, voice + OTA | 23.8 | 23.6 | **23.5** |
| Min largest internal block | 23.5 | 23.5 | **22.5** |
| Allocation failures | 0 | 0 | 0 |
| Connect time (TCP + TLS + WS upgrade) | 13–26 ms | 195–313 ms | 200–349 ms |
| WS task stack free (of 6144 B) | 2.9 KB | 2.9–3.1 KB | **2.2 KB** |
| UI, steady (fps, ms/frame) | 27.1, 16.5 | 27.4, 16.0 | 27.5, 15.9 |
| `/bench` full screen, idle / with voice | 14.4–15.3 / 10.4–11.1 | 14.7–15.8 / 10.5–11.4 | 14.7–15.7 / 10.7–11.2 |
| Voice upload | 0 drops | 0 drops, ~29–33 KB/s at the server | 0 drops |

- **The floors are not TLS.** In every mode, the windowed minimum is set by the HTTP API itself (cJSON
  for `/info`, `/bench`, `/ota`) and by voice recording, which costs about 4 KB, as the README already
  measures. TLS adds no lower floor. The windows that contain only TLS work (handshake/reconnect, steady
  state) stay at 27.8 KB.
- **CPU:** no measurable cost. Full-screen redraw rates match within noise. The 120 px `/bench` result
  while push-to-talk is held varies from 25 to 51 fps in every mode, because the voice level meter
  competes with it, so it can't separate the transports. ChaCha20-Poly1305 in software at 32 KB/s is
  well under 1 % of one core.
- **Reconnect:** after a server-side close, the device reconnects through the existing backoff
  (1, 2, 4 … s). Six back-to-back TLS 1.3 reconnects all succeeded. Internal free and PSRAM returned to
  baseline afterwards (no leak).
- **Wrong PSK:** the handshake fails (the server sees `bad record mac`, the device gets
  `ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED`), and the device keeps retrying with backoff. There is no 401
  any more, so nothing shows "re-pair" yet.
- **Static and flash cost** (TLS 1.2 + 1.3 client, PSK only, no certificate bundle): static D/IRAM
  +1.0 KB, image +47.6 KB. PSRAM: the peak during a handshake is about 10 KB above plain. The 16 KB IN
  record buffer is allocated in PSRAM only while a record is being received (dynamic buffers).

## Findings

1. **mbedTLS 3.6.5 bug: TLS 1.3 PSK-ephemeral only does not work.** With only
   `CONFIG_MBEDTLS_SSL_TLS1_3_KEXM_PSK_EPHEMERAL=y`, every ClientHello fails with `-0x6C00`
   (`SSL_INTERNAL_ERROR`, "No signature algorithms defined"). The client writes `signature_algorithms`
   for any ephemeral mode, but `mbedtls_ssl_sig_alg_is_supported()` accepts TLS 1.3 algorithms only
   when the certificate `EPHEMERAL` mode is compiled in. Workaround: `KEXM_EPHEMERAL=y`. That is
   harmless with PSK, because the client has no CA. If a server answered in certificate mode, the
   handshake would fail verification. That failure path was **not** exercised on the device. Dynamic
   buffers were not the cause: a build without them failed the same way.
2. **Node always sends TLS 1.3 session tickets.** `SSL_OP_NO_TICKET` only switches OpenSSL to stateful
   tickets, and Node has no option to set the number of tickets to zero. The device receives the
   tickets (`MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET`, which esp-tls handles) but never stores or
   offers them (`CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS` stays off). Without a `newSession` handler, Node
   keeps no session cache, so resumption cannot happen. Never add a `newSession` listener without
   calling its callback: that stalls the handshake. For an external PSK, Node reports
   `isSessionReused() === true` in TLS 1.3, so don't use that as a resumption check there. TLS 1.2
   sends no tickets and reports `false`.
3. **max_fragment_length is not needed.** mbedTLS compiles in the MFL extension, but esp-tls has no
   setter for it, and Node does not request it. With external allocation, the 16 KB IN buffer lives in
   PSRAM, so keep `IN_CONTENT_LEN=16384`. If PSRAM ever gets tight, the bridge can cap its record size
   with `tlsSocket.setMaxSendFragment(4096)` and the device can lower `IN_CONTENT_LEN` to match. That
   creates a contract between bridge and device, so it was not done.
4. **esp_websocket_client 1.x has no PSK option.** Its internally built SSL transport is not reachable.
   Use `ext_transport` with your own SSL + WS transports. The client then skips its own
   `esp_transport_ws_set_config` (path, headers), so the caller must set the path and
   `propagate_control_frames`. The client does not destroy an `ext_transport`, so the caller destroys
   both transports.
5. `pebble ota <device id>` (registry lookup) failed twice with "Could not reach the device HTTP
   API" or a timeout. `pebble ota <device IP>` worked every time. This is a separate issue in the bridge
   CLI, not part of the spike.

## Recommended configuration

### Kconfig (`sdkconfig.defaults`)

```
# Bridge transport v2: WSS with TLS-PSK (docs/research/tls-psk-spike.md)
CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y          # all mbedTLS allocations in PSRAM: this is what makes it fit
CONFIG_MBEDTLS_ASYMMETRIC_CONTENT_LEN=y
CONFIG_MBEDTLS_SSL_IN_CONTENT_LEN=16384      # Node sends up to 16 KB records; PSRAM
CONFIG_MBEDTLS_SSL_OUT_CONTENT_LEN=4096
CONFIG_MBEDTLS_DYNAMIC_BUFFER=y
CONFIG_ESP_TLS_PSK_VERIFICATION=y            # selects MBEDTLS_PSK_MODES and the PSK key exchanges
CONFIG_MBEDTLS_KEY_EXCHANGE_ECDHE_PSK=y
CONFIG_MBEDTLS_CHACHA20_C=y
CONFIG_MBEDTLS_POLY1305_C=y
CONFIG_MBEDTLS_CHACHAPOLY_C=y
CONFIG_MBEDTLS_SSL_RENEGOTIATION=n
CONFIG_MBEDTLS_SERVER_SSL_SESSION_TICKETS=n
CONFIG_MBEDTLS_TLS_CLIENT_ONLY=y
CONFIG_MBEDTLS_CERTIFICATE_BUNDLE=n          # nothing on the device uses a server certificate
# Only if TLS 1.3 is chosen instead:
# CONFIG_MBEDTLS_SSL_PROTO_TLS1_3=y
# CONFIG_MBEDTLS_HKDF_C=y
# CONFIG_MBEDTLS_SSL_TLS1_3_KEXM_PSK=n
# CONFIG_MBEDTLS_SSL_TLS1_3_KEXM_EPHEMERAL=y   # mbedTLS 3.6.5 workaround (finding 1)
# CONFIG_MBEDTLS_SSL_TLS1_3_KEXM_PSK_EPHEMERAL=y
# CONFIG_MBEDTLS_SSL_TLS1_3_COMPATIBILITY_MODE=n
```

The measured image had TLS 1.3 compiled in, which forces `CONFIG_MBEDTLS_CLIENT_SSL_SESSION_TICKETS=y`.
A TLS 1.2-only build can set it to `n`. That exact combination was not flashed, so re-run the
measurements once on it. `ESP_TLS_PSK_VERIFICATION` also compiles in plain PSK, which has no forward
secrecy, and RSA-PSK. The runtime ciphersuite list and the server policy below exclude both.

### Client (`main/pebble_bridge.c`, `run_session`)

```c
#include "esp_transport_ssl.h"
#include "esp_transport_ws.h"

static const int k_suites[] = {MBEDTLS_TLS_ECDHE_PSK_WITH_CHACHA20_POLY1305_SHA256, 0};
/* key = k_link (32 bytes, from NVS), hint = device_id hex; must outlive the session, wipe after. */
psk_hint_key_t psk = {.key = k_link, .key_size = 32, .hint = device_id_hex};

esp_transport_handle_t ssl = esp_transport_ssl_init();
esp_transport_ssl_set_psk_key_hint(ssl, &psk);
esp_transport_ssl_set_tls_version(ssl, ESP_TLS_VER_TLS_1_2);
esp_transport_ssl_set_ciphersuites_list(ssl, k_suites);
esp_transport_handle_t ws = esp_transport_ws_init(ssl);
esp_transport_set_default_port(ws, t->port);
const esp_transport_ws_config_t wcfg = {.ws_path = t->path, .propagate_control_frames = true};
esp_transport_ws_set_config(ws, &wcfg);

esp_websocket_client_config_t cfg = {
    .uri = uri,                 /* "wss://host:port/path" */
    .ext_transport = ws,        /* no Authorization header: the PSK authenticates */
    .buffer_size = WS_BUFFER,
    .task_stack = 6144,         /* TLS 1.2: >= 2.9 KB left; use 7168 for TLS 1.3 (2.2 KB left) */
    /* ... unchanged ... */
};
/* after esp_websocket_client_destroy(): */
esp_transport_destroy(ws);
esp_transport_destroy(ssl);
memset(&psk, 0, sizeof(psk));   /* and wipe the k_link copy */
```

`mbedtls_ssl_conf_psk` copies the key into the TLS config and zeroizes it when the config is freed.
Treat a run of handshake failures with a TLS alert (`ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED`) like today's
401: show "re-pair" and slow the retries down.

### Bridge (Node ≥ 22)

```js
const server = tls.createServer({
  minVersion: 'TLSv1.2', maxVersion: 'TLSv1.2',
  ciphers: 'ECDHE-PSK-CHACHA20-POLY1305',
  ecdhCurve: 'X25519',
  pskCallback: (socket, identity) => {          // identity = device_id hex
    const dev = registry.byDeviceId(identity);   // per-pair k_link
    if (!dev) return null;                       // -> unknown_psk_identity alert
    socket.deviceId = dev.id;
    return dev.kLink;
  },
  secureOptions: constants.SSL_OP_NO_TICKET | constants.SSL_OP_NO_RENEGOTIATION,
  // no 'newSession'/'resumeSession' listeners: no session cache, no resumption
});
server.on('secureConnection', (s) => httpServer.emit('connection', s));
httpServer.on('upgrade', (req, sock, head) => {
  if (!sock.deviceId) return sock.destroy();     // never upgrade an unauthenticated socket
  wss.handleUpgrade(req, sock, head, (ws) => onDevice(ws, sock.deviceId));
});
```

Check `getProtocol()` and `getCipher().name` on every accepted socket against the fixed policy, then check
`bridge_id` inside the protected hello (R2). Early data is off by default in OpenSSL (`max_early_data` 0).

## Risks and open points

- **Headroom is shared, not reserved.** The about 23.5 KB floor comes from voice plus the HTTP API, with
  or without TLS. BLE provisioning and light sleep (README: about 20 KB free with light sleep) were not
  combined with TLS. BLE pauses the bridge anyway.
- **mbedTLS upgrades** may fix or change finding 1. Pin the Kconfig and re-run this spike after an
  ESP-IDF bump.
- **The identity is sent in the clear** in both TLS versions. That is acceptable for an opaque random
  `device_id`, but don't derive it from the MAC address.
- **Not tested:** Node 22 specifically (the test used Node 26 / OpenSSL 4.1); a TLS 1.2-only build with
  client tickets off; a TTS download stream over TLS (only 4 KB state frames were received); the
  certificate-mode failure path in finding 1; a long soak (the longest session was a few minutes).
- **Connect time** grows from about 20 ms to 200–350 ms. That is invisible for a long-lived connection,
  but it adds to the reconnect time after Wi-Fi drops.
