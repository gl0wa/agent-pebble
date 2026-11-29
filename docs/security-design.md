# Security design: device transport v2

Addresses H1–H3 and M1/M5/M7 from [the 2026-11 review](reviews/2026-11-security-architecture.md). **Status: design, amended by the [design review](reviews/2026-11-security-design-review.md).** Where the
review and this text disagree, the **Decisions** section at the end wins, and the review's numbered
recommendations are normative for the wire details.

## Goals and non-goals
- A device talks only to the bridge it was paired with, and the bridge only to devices it paired. LAN peers,
  rogue mDNS responders and on-path attackers can neither read the stream nor inject into it.
- Credentials never cross the network in clear text, so captured traffic is useless.
- Displaying, administering (OTA/debug) and operating (approvals, voice actions) are separate grants.
- Only correctly signed firmware is accepted over OTA, and a bad image keeps its rollback path.
- **Non-goal:** resisting someone who has physical possession of the device and can dump its flash. We reduce
  that risk (revocation, optional NVS encryption, approvals off by default) and document what remains.

## Keys (per device, created at pairing, 32 random bytes each)
| Key | Held by | Used for |
|---|---|---|
| `k_link` | device NVS, bridge `devices.json` | The WebSocket handshake and session keys. Never sent after pairing. |
| `k_admin` | device NVS, bridge `devices.json` | Signing HTTP management requests (OTA, reboot, debug, BLE trigger). |

Pairing (USB `pebble.provision`, BLE `pebble-token`) writes both keys in one NVS transaction (M6). A physical
connection or a PIN-protected BLE session is the trust anchor.

## WebSocket session (protocol v2)
1. The device connects to `ws://<bridge>/device` with `X-Pebble-Device: pebble-xxxx` and **no credential**. The mDNS
   result is only an address hint.
2. Bridge → device: `{"t":"auth.challenge","v":2,"nb":"<32 hex>"}`.
3. Device → bridge: `{"t":"auth.response","nd":"<32 hex>","mac":HMAC-SHA256(k_link, "pebble/v2/device|" + id + "|" + nb + "|" + nd)}`.
4. The bridge verifies in constant time. On success it sends `{"t":"auth.ok","mac":HMAC(k_link, "pebble/v2/bridge|" + id + "|" + nb + "|" + nd)}`.
   The device verifies this before trusting anything. **That check authenticates the bridge (H1).**
5. Session keys: HKDF-SHA256(ikm=`k_link`, salt=`nb‖nd`, info=`"pebble/v2/session"`) produces 64 bytes:
   `k_b2d‖k_d2b`.
6. Every later frame is a **binary** WS frame: `type(1) ‖ counter(8, BE) ‖ ChaCha20-Poly1305(ciphertext ‖ tag16)`.
   - The nonce is `dir(4) ‖ counter(8)`, where `dir` is `"B2D\0"` or `"D2B\0"`. The AAD is `type ‖ counter`.
   - `type` is `0x01` for a JSON frame (the v1 frame set, unchanged) and `0x02` for a PCM audio chunk.
   - Counters start at 0 and must increase strictly; a gap, a replay or a failed tag closes the connection.
7. Rekeying: the bridge may send `{"t":"rekey","link":"<hex>","admin":"<hex>"}` inside the session. The device commits
   both keys atomically, replies `{"t":"rekey.ok"}`, and the bridge then commits.
8. Limits are checked before decrypting: frames ≤ 16 KiB, a handshake within 5 s, at most 8 unauthenticated sockets
   per IP and 32 in total, and audio ≤ 4 KiB per frame only while a voice or playback stream is open (M2).

mbedTLS on the ESP32-S3 provides HMAC, HKDF and ChaCha20-Poly1305. The memory cost is small compared with TLS, which
needs about 40 KB per session.

## HTTP management API
`Authorization: Pebble-HMAC id=pebble-xxxx,ts=<epoch>,nonce=<32 hex>,sig=<hex>`, where
`sig = HMAC(k_admin, METHOD\nPATH?QUERY\nts\nnonce\nhex(sha256(body)))`.
- The device rejects a request when |ts − now| > 300 s or the nonce has been seen (it keeps a ring of the last 64
  nonces). Until its clock has synced it accepts only requests that arrive inside an authenticated bridge session.
- `POST /ota` must carry `X-Content-SHA256`. The device hashes while streaming and calls
  `esp_ota_set_boot_partition` only if both the hash and the image signature verify.
- The CLI checks the device id against `/info` (signed) before uploading.
- Slow-request protection: a 10 s receive timeout, one management request at a time, and OTA in its own task (M3).

## Firmware signing (H2)
- `CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT` + `CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT`, using the
  ECDSA-P256 or RSA-3072 scheme that the ESP32-S3 supports without eFuses. **No eFuses are burned.**
- The running app embeds the public key and verifies the next image with it.
  - **Release builds** are signed in CI with a key kept in a protected GitHub environment.
  - **Developer builds** are signed with a local key at `<configDir>/signing/dev.pem`, created by `pebble keys init`
    and never committed.
  - Moving a device between the release and developer keys needs one USB flash.
- Board binding: the app description carries the board id. OTA rejects an image for a different board, or one older
  than the running image unless `--allow-downgrade` is passed (a signed flag).
- Marking an image valid requires local health: board init OK, display flushing, at least 30 s up and a **completed
  v2 handshake** (`auth.ok` verified). A bare `hello` is not enough, and the result is logged.
- Release builds compile without the debug endpoints (`CONFIG_PEBBLE_DEBUG_ENDPOINTS=n`, M7). Developer builds keep them.

## Approvals and actions from the device (H3, M1)
- Each device has **grants** in `devices.json`. The default is `["display"]`. Granting more is an explicit host
  action: `pebble devices grant pebble-xxxx respond|voice|admin`, revoked with `pebble devices revoke …`.
  Responding requires both `respond.enabled` and the device's `respond` grant.
- Each offered request carries a single-use `challenge` (16 random bytes) bound to (device, request, options).
  `respond` must echo it within 120 s. The bridge rechecks that the request is still live, then dispatches.
- By default devices may only offer **Approve once** and **Deny**. Session-wide or always-allow decisions stay on the
  computer unless `respond.allowSessionWide` is set.
- Every device-originated action posts a host notification ("Approved on pebble-xxxx: <summary>") and an audit line.
- **Context (M1):** approvals carry `summary`, the command or file path truncated to 96 characters, and `detail`, up to
  280 characters, so the user knows what they are approving. This is the only transcript-derived content the device
  receives, and only while an approval is pending. Turning off `respond.showDetails` hides it.
- **Residual risk:** someone holding the device, or its flash contents, can approve whatever is pending while
  they hold it. Mitigations: grants default off, revocation, the host notifications, and optional NVS encryption
  (an HMAC-based NVS key, no flash encryption eFuses).

## BLE provisioning (M5)
- The PIN grows to 8 digits. After 5 failed sessions the device stops for that boot. The PIN is never served over
  HTTP, and `/info` reports only `ble.state`.

## Migration from v1
- The bridge accepts v1 bearer connections only with `--legacy-v1`, and only for devices registered before v2.
- A v1 device updated to v2 firmware uses its old 64-hex token as a one-time `k_link` seed. After the first v2
  handshake the bridge immediately sends `rekey`, because the old token was exposed in clear text, and drops the old
  token from the registry.

## Decisions after the design review (binding)

| # | Decision |
|---|---|
| R1 | **No in-band migration.** Every v1 device is re-paired over USB with fresh, independent `k_link`/`k_admin` and random 16-byte `bridge_id`/`device_id`. The v1 bearer is retired on both WS and HTTP. Rollback into a v1 image is a legacy state: use USB recovery. |
| R2 | **Transport = WSS with TLS-PSK if the spike fits.** The target is TLS 1.2 `ECDHE-PSK-CHACHA20-POLY1305`, or TLS 1.3 PSK with (EC)DHE when both mbedTLS and Node support it. There is no resumption, renegotiation or early data. PSK identity = `device_id` hex, PSK = `k_link`, and the bridge checks `bridge_id` inside the protected hello. **Spike first:** measure the internal heap minimum and largest block during the handshake, display, voice and OTA. If it doesn't fit, implement the custom record layer exactly as in review #3/#4. |
| R3 | **Enrollment over USB only** (review #5). A versioned staged device record is committed atomically, and the host registry promotes a matching generation. BLE provisioning sets **Wi-Fi only**: `pebble-token` is disabled until Security 2 with a QR-delivered secret exists. |
| R4 | **HTTP management:** device-issued challenges and signed requests and responses, exactly as in review #6/#7. No timestamps. |
| R5 | **OTA:** verify the complete upload and its length/digest before choosing the boot slot (review #8). |
| R6 | **Signed apps:** RSA-PSS-3072 update-only (review #9). Developers get a local key via `pebble keys init`; releases are signed in a restricted CI job. Moving a device between keys goes over USB. |
| R7 | **Board/version binding** through a custom signed app descriptor, a version floor, and validity only after sustained local health (review #10). `CONFIG_PEBBLE_DEBUG_ENDPOINTS` is **off by default**, including `/bench`, `/debug/*`, `/debug/ptt` and `/debug/bridge`. Developer builds opt in. |
| R8 | **Grants** (review #11): `display` by default, with `respond` and `voice` granted explicitly per device. The user has chosen to approve on the device, so a device that holds the `respond` grant may approve **single-shot** offers with no extra host confirmation. Session-wide and always-allow decisions stay host-only. Voice mutations require the `voice` grant. Admin authority belongs to the host CLI, through `k_admin`. |
| R9 | **Offers** (review #12) are single-use and bound to the device session, environment, request instance and a frozen option and context snapshot. Requests whose context is absent or truncated in a way that hides scope are shown read-only. A redacted structured summary is shown on the device. |
| R10 | **No NVS encryption** in the no-eFuse profile (review #13). The physical-loss residual risk is documented. |
