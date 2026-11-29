# AgentPebble transport v2 design review

Reviewed the [v2 proposal](../security-design.md) against the [v1 protocol](../protocol.md), findings H1–H3
and M1–M7 in the [architecture review](2026-11-security-architecture.md), and ESP-IDF v5.5.2 source.
The release blockers are trusted re-enrollment, fresh management authorization, the exact signing and
rollback policy, and the authority granted to the device. Transport interoperability and heap use still
need measurement on the target.

## Transport and enrollment

1. **Must — Re-pair each v1 device with fresh keys over a trusted channel (H1, H3).** A v1 token may
   already be known to a LAN observer. Any handshake using that token, including one that derives a new
   key from it, inherits that trust. The proposed encrypted `rekey` also exposes both replacement keys
   to a holder of the old token with a session capture. For the USB cutover, install a trusted signed
   v2 image, generate independent 32-byte link and management keys, enroll with display only, verify
   the new connection, and retire the v1 registry entry and bearer on both HTTP and WS. Treat rollback into
   any v1 slot, including factory fallback, as a legacy security state. At cutover arrange a trusted v2
   recovery image or keep legacy firmware off the LAN until recovered. Preserve provisioning backups per the
   recovery procedure. If a temporary `--legacy-v1` listener is necessary, isolate it on a trusted network
   with an explicit device allowlist and expiry, suppress sensitive content, revoke all action grants, and
   keep v2 devices from ever falling back. The flag affects bridge WS only. Old firmware still exposes its
   own v1 HTTP API and needs isolation too. [v1 transport and authorization](../protocol.md#transport)

2. **Should — Measure WSS with TLS-PSK before building a record protocol (H1).** On ESP-IDF 5.5.2,
   benchmark a single authenticated WSS connection with mbedTLS external-PSRAM allocation, asymmetric
   buffers and dynamic buffers. Keep the incoming record buffer compatible with the bridge's TLS
   record size. Use a per-pair PSK, a stable opaque PSK identity mapped to the device on
   the Node 22 server, and a fixed permitted cipher/version policy. Prefer a mutually supported
   ephemeral PSK mode for forward secrecy. Test the actual TLS 1.3 PSK modes and cipher/hash match or a
   constrained TLS 1.2 ECDHE-PSK profile. Check the negotiated parameters and disable early data,
   renegotiation and resumption for the first release. The pinned WS client exposes `ext_transport`
   and ESP-IDF's SSL transport exposes a PSK setter. Test that integration, including the identity
   mapping on the accepted connection and authentication before the WS upgrade. Measure minimum free
   internal heap and largest internal block during handshake, reconnect, display, voice and concurrent
   OTA. The draft's 40 KB figure gives no basis for an internal-RAM cutoff on a board with PSRAM.
   If WSS fits, use its record layer directly. If it fails the measured budget, an interoperable
   `Noise_NNpsk0_25519_ChaChaPoly_SHA256` implementation gives PSK authentication and forward secrecy
   for completed sessions. Bind the v2 context in the prologue, keep handshake payloads empty, and require
   initiator transport-key confirmation before dispatch. The first Noise message can be replayed and has
   no ephemeral DH contribution yet. KKpsk adds two pre-pinned static keys and a second enrollment and
   rotation problem. Use it only if independently pinned asymmetric identities are a requirement.
   If no maintained Noise implementation fits both platforms, the PSK-only profile below is a small
   fallback. Document that later `k_link` disclosure permits decryption of recorded sessions.
   [Node 22 PSK API](https://nodejs.org/docs/latest-v22.x/api/tls.html#pre-shared-keys)
   [ESP-IDF mbedTLS options](https://github.com/espressif/esp-idf/blob/v5.5.2/components/mbedtls/Kconfig)
   [ESP-IDF PSK transport API](https://github.com/espressif/esp-idf/blob/v5.5.2/components/tcp_transport/include/esp_transport_ssl.h#L236)
   [Noise PSK patterns](https://noiseprotocol.org/noise.html#pre-shared-symmetric-keys)

3. **Must — Specify the handshake and state machine byte for byte if retaining the PSK-only design (H1).**
   With unique, uniformly random per-pair keys and fresh nonces from both peers, the proposed role
   labels prevent reflection and the ordered nonces protect against replay. The version label implicitly
   separates v2 only if both peers enforce the same version. Bind the actual version and both identities
   in the proofs and KDF. Send the bridge ID in the challenge and match it to a value stored at pairing.
   The pinned identity is public and the PSK proves possession. mDNS supplies an address only. Assign
   persistent random 16-byte bridge and device IDs and use the short names as display labels. The
   following fixed v2 profile defines the wire order and KDF inputs.

   ```text
   B -> D  auth.challenge(v=2, bridge_id, nb)
   D -> B  auth.response(nd, proof_d)
   B -> D  auth.ok(proof_b)
   D -> B  encrypted v2 hello at D2B counter 0
   B -> D  encrypted v2 hello at B2D counter 0, then state

   context = ASCII("AgentPebble WS") || 0x00 || u16be(2) ||
             bridge_id[16] || device_id[16] || nb[16] || nd[16]
   prk = HKDF-Extract-SHA256(salt = nb || nd, IKM = k_link)
   derive(label) = HKDF-Expand-SHA256(prk, ASCII(label) || 0x00 || context, 32)
   proof_d = HMAC-SHA256(derive("device proof"), context)
   proof_b = HMAC-SHA256(derive("bridge proof"), context)
   k_d2b = derive("device traffic")
   k_b2d = derive("bridge traffic")
   ```

   IDs, nonces and full proofs are fixed-width lowercase hex on the JSON wire and decoded to bytes for
   cryptography. Require exact messages in order, a small byte/depth cap, no duplicate fields, fixed-length
   constant-time proof checks and a deadline from socket admission. The header selects the enrolled ID.
   Any post-authentication `hello` identity/version must agree. The device sends its first protected
   message only after verifying `auth.ok`. The bridge admits the session and publishes state or accepts
   other messages only after validating the device's protected hello. Generate fresh nonces on every
   connection using a CSPRNG with an initialized entropy source, including ESP hardware RNG with active
   entropy. Reject mismatches and close with no downgrade. A symmetric key authenticates either endpoint
   to its peer and leaves transport metadata and connection disruption visible to the LAN.
   [RFC 5869](https://www.rfc-editor.org/rfc/rfc5869)
   [ESP-IDF RNG requirements](https://docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32s3/api-reference/system/random.html)

4. **Must — Keep record and admission limits in the transport contract (M2, M4).** The proposed
   96-bit nonce, disjoint direction keys and authenticated type/counter are sound provided counters
   never repeat for a given key. Carry one full record per WS binary **message** and bound the whole
   reassembled message, including the 25 bytes of record overhead, to 16 KiB. Disable WS compression.
   Define the record exactly as follows:

   ```text
   header = type:u8 || sequence:u64be
   nonce  = (ASCII("D2B") or ASCII("B2D")) || 0x00 || sequence:u64be
   record = header || AEAD_Seal(k_direction, nonce, AAD=header, plaintext)
   AEAD_Seal output = ciphertext || 16-byte tag
   ```

   Maintain exact next sequence per direction, starting at zero, and advance on verified receipt or
   irrevocable send. Serialize sends and close on ambiguous write failure, gaps, invalid tags or
   overflow. Reconnect well before wrap and discard buffered records with the session. Node must use
   BigInt or byte buffers for the counter. Validate lengths before allocation, then authenticate before
   parsing, dispatching, or treating a message as liveness. Cap PCM plaintext at 4096 bytes, check
   alignment and require the corresponding granted stream to be open. Keep native WS control messages
   separate from authenticated application liveness. Parse JSON once with depth, UTF-8, numeric and
   type checks, including a finite, in-range, authenticated clock update. Bound pre-upgrade header work
   and rates, unauthenticated and authenticated sockets, per-device traffic and send queues. Cache a
   bounded, validated registry snapshot with live revocation. Use per-device and global crash
   retention limits that survive reconnects. Add Node/firmware vectors, including malformed
   handshakes, record boundaries, counters, fragmented messages and bad tags. The fallback needs
   `CONFIG_MBEDTLS_HKDF_C`, `CONFIG_MBEDTLS_CHACHA20_C`, `CONFIG_MBEDTLS_POLY1305_C` and
   `CONFIG_MBEDTLS_CHACHAPOLY_C` enabled. [RFC 8439 AEAD](https://www.rfc-editor.org/rfc/rfc8439#section-2.8)
   [ESP-IDF mbedTLS options](https://github.com/espressif/esp-idf/blob/v5.5.2/components/mbedtls/Kconfig)

5. **Must — Make local enrollment recoverable and keep weak BLE out of v2 (M5, M6).** Start with USB.
   Enable BLE key enrollment only over ESP-IDF protocomm Security 2 (SRP-6a plus AES-GCM) with a fresh,
   high-entropy out-of-band enrollment secret such as a device-displayed QR code. A longer decimal
   PIN with a retry limit leaves Security 1's offline guessing problem. Require a local gesture to
   start re-enrollment, enforce a short lifetime and attempt budget, keep the proof off all diagnostics,
   and stop after success. For both transports, stage one versioned device record covering bridge ID
   and address, keys, and Wi-Fi fields. Keep old state active while a pending key is used only to test
   connectivity and prove the new pairing. With explicit local authorization, commit the complete
   record as a unit on the device and promote the matching pending registry generation on the host.
   Specify idempotent commit and recovery against lost acknowledgments, resets and expiry. An NVS
   commit plus a host registry write does not make a distributed transaction. Keep ordinary key
   rotation on this enrollment path for the first release. If in-band rotation is added later, gate
   administration separately from `k_link`, stage by generation, prove possession on a fresh session
   with the new key, expire overlap and revoke old sessions. Use local re-pairing whenever a key may
   have leaked. [ESP-IDF protocomm security schemes](https://docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32s3/api-reference/provisioning/protocomm.html)

## HTTP management and OTA

6. **Must — Make freshness independent of the clock and authenticate device replies (H1).** A request
   can remain acceptable for up to 600 seconds with a symmetric ±300-second check. A 64-entry last-seen
   ring forgets live nonces under load and forgets every nonce on reboot. Prefer a device-generated
   16-byte challenge for each request, scoped to the device and active management key generation,
   with a short monotonic deadline (for example 30 seconds to admit the upload). Bound challenge
   issuance and storage, and atomically consume a live challenge after validating the request HMAC
   and before acting. A reboot invalidates every outstanding challenge. Use a fresh client nonce
   for the signed challenge response so the CLI authenticates the device before sending an upload.
   Give signed `/info` and OTA replies a distinct domain and bind the authenticated request, status
   and exact response bytes. An ID in a plaintext JSON reply is only a label. If retaining timestamps,
   retain every admitted nonce through its full acceptance interval, reject requests when the cache
   is full, and handle reboot and clock steps with a fresh device-authenticated epoch. Fail closed
   while the clock is untrusted. Access through an authenticated bridge session needs a defined
   encrypted management command with its own admin authorization. A live bridge connection does
   not authenticate a separate HTTP client.

7. **Must — Authenticate exactly what the HTTP handler executes (H1, M3).** Define a strict, small
   origin-form grammar. Use literal allowlisted methods and paths and preferably no queries.
   Use fixed-order enum options or put parameters in a signed body. For routes that keep queries,
   reject duplicate keys, alternate encodings, empty ambiguities and any target outside the canonical
   grammar, and use the same validated representation for signing and dispatch. Reject duplicate
   security headers, invalid lengths, transfer and content encodings, and redirects. Confirm that
   the HTTP parser enforces this before dispatch. ESP-IDF's single-header accessor returns the first
   match. Use a fixed body length, bounded before casting or allocating, and verify the hash of the raw
   body with SHA-256 of zero bytes for an empty request. This challenge-based profile binds plaintext
   HTTP requests and responses.

   ```text
   request = LF_join("pebble/v2/http/request", bridge_id_hex, device_id_hex,
                     challenge_hex, method, target, length_decimal, sha256_body_hex, flags)
   X-Content-SHA256 = sha256_body_hex
   request_mac = hex(HMAC-SHA256(k_admin, request))
   Authorization = "Pebble-HMAC id=" || device_id_hex || ",challenge=" ||
                   challenge_hex || ",sig=" || request_mac
   challenge_mac = hex(HMAC-SHA256(k_admin, LF_join("pebble/v2/http/challenge",
                     bridge_id_hex, device_id_hex, client_nonce_hex, challenge_hex)))
   response_mac = hex(HMAC-SHA256(k_admin, LF_join("pebble/v2/http/response",
                     sha256_request_hex, status_decimal, sha256_response_body_hex)))
   ```

   Inputs are ASCII with canonical decimal, lowercase fixed-width hex and no trailing LF. Use the
   exact `Content-Length` and a canonical `X-Pebble-Flags` value (for example `-` or `allow-downgrade`
   on eligible builds), and derive the effective policy from those authenticated values. Reserve the
   request from headers and the claimed digest before opening the body path. Verify reply MACs before
   reporting identity or success. HTTP HMAC provides integrity and at-most-once execution with the
   challenge state. On-path peers can still see and relay the exact request and its response or
   block delivery. Keep sensitive diagnostics on an encrypted channel or USB.
   [ESP-IDF header accessor](https://github.com/espressif/esp-idf/blob/v5.5.2/components/esp_http_server/src/httpd_parse.c#L1059)

8. **Must — Check the complete upload before selecting a boot slot (H2, M3).** Authorize headers,
   consume the challenge, reserve one OTA worker, validate length against the inactive slot and
   inspect any early descriptor only for cheap rejection. Stream into the inactive app slot while
   hashing. Require exactly the signed request length and matching digest before calling
   `esp_ota_end`. Require `ESP_OK`, enforce the verified image's exact extent including signing
   padding and signature sector, and read the board/variant and version from signed image metadata.
   An app-side `esp_image_verify` with the uploaded length as the partition length returns the
   verified length in `image_len`, which must equal the upload. This prevents accepting stale slot
   bytes or an ignored suffix. Only then call `esp_ota_set_boot_partition` and check its
   return before acknowledging and scheduling reboot. The host should hash and upload the same
   fixed artifact. Enforce absolute monotonic deadlines for headers, initial descriptor and the
   full upload, plus a bounded idle wait. ESP-IDF's receive timeout alone applies per read. Use a
   connection/header deadline at the parser or transport boundary and the asynchronous request API
   to hand work to a bounded worker. On every failure, abort a still-open handle, finish the
   asynchronous request, close the socket and clear OTA UI/power and busy state. `esp_ota_end` frees
   its handle even on verification failure. Avoid debug or reboot actions racing a live OTA.
   [ESP-IDF OTA implementation](https://github.com/espressif/esp-idf/blob/v5.5.2/components/app_update/esp_ota_ops.c#L438)
   [ESP-IDF verified image length](https://github.com/espressif/esp-idf/blob/v5.5.2/components/bootloader_support/src/esp_image_format.c#L1066)
   [ESP-IDF HTTP server API](https://github.com/espressif/esp-idf/blob/v5.5.2/components/esp_http_server/include/esp_http_server.h#L780)

## Firmware trust and recovery

9. **Must — Specify RSA-3072 and the pinned ESP-IDF verification semantics (H2).** For the ESP32-S3
   on ESP-IDF 5.5.2, use the Secure Boot V2 **RSA-PSS-3072 image format** in update-only mode.
   The S3 exposes the RSA choice. The ECDSA choices have different target dependencies. Apply
   an S3-specific profile and validate other chip targets separately. Use these settings for
   externally signed releases.

   ```kconfig
   CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT=y
   CONFIG_SECURE_SIGNED_APPS_RSA_SCHEME=y
   CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT=y
   CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y
   # CONFIG_SECURE_BOOT_BUILD_SIGNED_BINARIES is not set
   # CONFIG_SECURE_BOOT is not set
   # CONFIG_SECURE_FLASH_ENC_ENABLED is not set
   # CONFIG_BOOTLOADER_APP_ANTI_ROLLBACK is not set
   # CONFIG_NVS_ENCRYPTION is not set
   ```

   The first three enable the derived `CONFIG_SECURE_SIGNED_APPS` and `CONFIG_SECURE_SIGNED_ON_UPDATE`.
   The boot-only Kconfig option is unavailable for this RSA profile. A local developer can instead
   set `CONFIG_SECURE_BOOT_BUILD_SIGNED_BINARIES=y` and `CONFIG_SECURE_BOOT_SIGNING_KEY` to a private RSA
   key path. Sign release app-only artifacts using the v2 ESP-IDF signing tooling in a restricted
   job. Verify the expected release key and package the same signed app into the factory image.
   Keep the private key out of ordinary build jobs, artifacts and logs.

   `esp_ota_end` and `esp_ota_set_boot_partition` go through app-side image verification.
   With hardware Secure Boot off, ESP-IDF trusts the first eligible public-key digest from the
   running app's appended signature blocks and verifies the incoming image in signature position
   zero against it. Package exactly one signature in position zero. The trust anchor comes from
   the installed image's signature block. The running image is assumed trusted and an image built
   with this profile but flashed unsigned can abort at startup. Physical flash writes and ordinary
   bootloader selection remain outside this protection. Plan USB installation of the first signed
   image and USB recovery for key loss, compromise or dev/release switches. Dual-signing a
   transition does not activate a second trusted key in stock update-only mode. For a hobby
   deployment, use USB rotation before considering a custom transition verifier.
   [ESP32-S3 capability](https://github.com/espressif/esp-idf/blob/v5.5.2/components/soc/esp32s3/include/soc/soc_caps.h#L525)
   [ESP-IDF Kconfig](https://github.com/espressif/esp-idf/blob/v5.5.2/components/bootloader/Kconfig.projbuild#L497)
   [ESP-IDF update verifier](https://github.com/espressif/esp-idf/blob/v5.5.2/components/bootloader_support/src/secure_boot_v2/secure_boot_signatures_app.c#L164)
   [Espressif update-only signing guide](https://docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32s3/security/secure-boot-v2.html#signed-app-verification-without-hardware-secure-boot)

10. **Must — Bind images to the board and preserve rollback and recovery (H2, M7).**
    Use a format-versioned custom app descriptor in the signed image for the exact board variant and
    a monotonic release sequence. Use the descriptor from the verified slot for final policy and
    enforce a remote-install version floor equal to the higher of the current version and the
    highest validated release in NVS. Advance the persisted floor only after marking the new
    **running** app valid, and reconcile it on startup after an interrupted write. Leave IDF's
    automatic rollback to the last known-good slot available. Use USB for production downgrade
    recovery and handle same-version development builds in the developer profile. Version policy
    in NVS is software-only.
    During `PENDING_VERIFY`, require sustained local display, board, storage and task health. An
    authenticated v2 exchange tests protocol upgrade compatibility when the bridge is available.
    Provide a local confirmation or USB recovery path for an offline, unpaired or migrating device.
    At a bounded deadline, explicitly roll back an unhealthy image if a safe fallback exists, and
    guide the user to recovery otherwise. Report the actual return from the IDF validity/rollback
    API. Make `CONFIG_PEBBLE_DEBUG_ENDPOINTS` default off, include `/bench` in the gate, and prefer
    local USB for destructive diagnostics. Assert effective Kconfig and route inventory in release
    CI and exercise unsigned, wrong-key, wrong-board, downgrade, truncation, power-loss, failed
    health and bridge-offline cases on a device. [ESP-IDF custom app descriptor](https://docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32s3/api-reference/system/app_image_format.html#application-description)
    [Existing debug routes](../../firmware/main/pebble_http.c)

## Device authority and privacy

11. **Must — Enforce an explicit grant at every privileged dispatch (H3).** Keep display-only
    enrollment. Use centralized bridge policy for a current per-device grant and an appropriately
    scoped upstream operate credential on the specific source. Split voice capture/status from
    voice operations or require the operation grant for every mutating voice action. If an
    independently revocable operation credential is needed, enroll it separately on host opt-in
    and require a separate proof in addition to link authentication. A host-side grant alone makes
    all holders of a granted link key equivalent for that device's operations. It also does not
    enforce the on-device gesture. Default consequential approvals and voice operations to final
    confirmation on the trusted host. Keep always-allow and session-wide decisions host-only.
    Define `admin` as authority held by the host CLI. A field in the host registry cannot revoke a
    stolen `k_admin` against a direct device HTTP endpoint. Rotate that key at the device on
    revocation, or require a live policy check through a separately authenticated admin channel.
    The WS session must not grant administration by itself. [H3 and M1](2026-11-security-architecture.md#h3-a-display-credential-can-authorize-t3-actions-when-responding-is-enabled)

12. **Must — Make offers single-use and show decision context before allowing a choice (H3, M1).**
    Key each offer by the authenticated device/session, upstream environment and request instance,
    and a frozen snapshot of its options and displayed context. Use a monotonic expiry and clear
    offers on disconnect, revocation, request change or expiry. Bind a response to an offered option
    (one token for an immutable set is enough if the exact option is rechecked). Atomically consume
    the offer and claim the live upstream request across all sessions before awaiting dispatch.
    Recheck live authority at the actual send boundary. Use upstream idempotency if available, or
    treat an ambiguous delivery as pending reconciliation before offering retries. Apply the same
    rules to the confirmed transcript, destination and action for voice. Make approvals display-only
    if details are absent, hidden or truncated in a way that omits relevant scope, targets or arguments.
    Project a privacy-reviewed, bounded summary from structured data and redact secrets and home paths
    before projection. Audit actual outcomes with minimal identifiers. Keep raw commands, paths and
    transcripts out of notifications and durable logs by default. The hold is a local confirmation
    gesture. The offer token provides freshness and request binding. A stolen unlocked device or an
    extracted operating credential still carries its granted authority until revoked.
    [Current bridge dispatch](../../bridge/src/device/server.ts#L276)

13. **Must — Leave HMAC-backed NVS encryption disabled in the no-eFuse profile (H3).** ESP-IDF derives the
    NVS encryption keys from an HMAC_UP eFuse key and can program an empty eFuse block when generating
    keys. It avoids **flash encryption** eFuses and still burns an eFuse. Keep the no-eFuse profile
    explicit. Document that physical loss can disclose stored pairing and Wi-Fi credentials, and that
    recovery consists of revoking device sessions and grants, rotating keys and rotating affected Wi-Fi
    credentials. Keep the host's registry private and exclude secrets from logs.
    [ESP-IDF HMAC NVS key generation](https://github.com/espressif/esp-idf/blob/v5.5.2/components/nvs_sec_provider/nvs_sec_provider.c#L159)
