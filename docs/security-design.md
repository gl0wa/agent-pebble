# Security design: device transport v2

The [implementation contract](protocol.md#transport-v2-secure--implementation-contract)
defines the wire format. The [design review](reviews/2026-11-security-design-review.md) supplies
the detailed threat analysis. The decisions at the end record the scope of v2.

## Identities and transport

USB enrollment creates a random 128-bit device identity and a stable bridge identity. Each device
gets two independent 256-bit keys. The bridge stores them in the private, atomically updated
`devices.json`.

| Key | Purpose |
|---|---|
| `k_link` | Authenticates a TLS 1.2 session using ECDHE-PSK with ChaCha20-Poly1305. |
| `k_admin` | Authenticates HTTP management challenges, requests and responses. |

The device connects to `wss://<bridge>:8787/device` and checks the enrolled bridge identity inside
the protected hello. The bridge binds the device hello and enrollment generation to the TLS PSK
identity. It permits one session per device and caps admission at four in progress per IP, 16 total,
and 10 seconds through the WebSocket upgrade. There are no tickets, session resumption or
renegotiation. mDNS provides address hints. USB enrollment rotates keys and generations, and BLE
provisioning sets Wi-Fi credentials.

## HTTP management and firmware signing

The CLI verifies a device-issued challenge before sending a signed request and verifies the
status and exact response body before reporting the result. HMAC authenticates the exchange over
HTTP. An observer on the network can still read the payloads or block delivery. The device validates
the upload length and digest before selecting a boot slot.

ESP32-S3 developer builds use update-only RSA-PSS-3072 signing without hardware secure boot or
flash encryption. The running signed app verifies the next image against its signing key. The
signed descriptor binds the board and firmware sequence. The device enforces its version floor
unless an eligible developer build receives the signed `allow-downgrade` flag. An updated app
needs 30 seconds of local health and either a completed v2 session or local confirmation to be
marked valid. Moving between signing keys requires a USB flash.

The developer key is at `<configDir>/signing/dev-rsa3072.pem`. Keep it out of the repository and
reuse it for future builds for the same devices. Release signing uses a separate protected key.

## Grants and approvals

Enrollment starts with the `display` grant. Grant `respond` or `voice` explicitly with
`pebble devices grant <device-id> respond|voice`. Each mutation also requires an operate credential
for the target T3 environment. Administration uses `k_admin` through the host CLI.

Offers expire after 120 seconds and bind the device session, environment, request instance and
options to the context shown. The bridge consumes the offer before dispatch, rechecks live
authority and withholds action choices when the scope cannot be shown in full. Session-wide and
always-allow decisions are available in T3. Voice confirmations bind the transcript and destination
to the same recording session. Host notifications and audit lines record outcomes without raw
commands, paths or transcripts.

The no-eFuse profile keeps NVS encryption off. Physical flash access can expose pairing and Wi-Fi
credentials. Revoke the lost device on the bridge and rotate affected keys and Wi-Fi credentials.
If only a grant changes, the existing HTTP management key remains valid until USB re-enrollment.

## MIGRATION from v1

Use a firmware checkout that includes the v2 implementation and ESP-IDF 5.5. The example targets
the Waveshare ESP32-S3. Use the board defaults for your actual ESP32-S3 device. For a device that
already requires signed updates, build with its existing signing key or recover over USB.

1. Create the development signing key and build with update-only verification. Run from the
   repository root with the ESP-IDF environment loaded.

   ```sh
   bridge/bin/pebble keys init
   signing_key=$(bridge/bin/pebble keys path)
   migration_build=$(mktemp -d)
   cat > "$migration_build/signing.defaults" <<EOF
   CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT=y
   CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT=y
   CONFIG_SECURE_SIGNED_APPS_RSA_SCHEME=y
   CONFIG_SECURE_BOOT_BUILD_SIGNED_BINARIES=y
   CONFIG_SECURE_BOOT_SIGNING_KEY="$signing_key"
   EOF
   idf.py -C firmware -B "$migration_build/build" \
     "-DSDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.ws_amoled_175c;$migration_build/signing.defaults" build
   ```

2. Upload the signed app while the device is still running v1. Replace `<legacy-id>` with the
   registered `pebble-xxxx` ID. Start the updated bridge in a separate terminal with
   `bridge/bin/pebble run --legacy-v1 --legacy-device <legacy-id>` if you need the v1 WebSocket
   connection during migration. Otherwise start the updated bridge with the usual command.
   Use your regular config directory and one daemon on the device port. The legacy WebSocket
   carries display data with both mutation grants disabled.

   ```sh
   bridge/bin/pebble ota --legacy-v1 <legacy-id> --bin "$migration_build/build/agentpebble.bin"
   ```

3. After reboot, enroll over USB as soon as the console is available and close any serial monitor
   before running the command. The device needs a v2 bridge on its configured address. Preserved
   Wi-Fi settings can be changed with `--ssid` and `--wifi-pass-file` if needed.

   ```sh
   bridge/bin/pebble enroll --port <tty>
   bridge/bin/pebble devices
   bridge/bin/pebble info <device-id>
   ```

   Wait for the enrolled device to connect and for the image to become valid. If the enrollment
   reply is lost, retry on the same USB port with the same options. The bridge resends the pending
   device ID, generation and keys. A matching acknowledgement promotes the record and removes the
   associated v1 registration. If the device rolls back before confirming the new image, recover
   over USB.

4. Retire v1 by starting the bridge with `bridge/bin/pebble run` or the standard user service.
   Remove any migration flags from the service command. Omit `--legacy-v1` on future OTA uploads.
   Reapply any desired `respond` and `voice` grants to the new device ID.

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
