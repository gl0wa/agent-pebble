# Releasing AgentPebble

Firmware releases use SemVer tags such as `v0.2.0` and `v0.3.0-rc.1`. Keep
`firmware/version.txt` in sync for local builds. The tag workflow passes the version without
the `v` prefix to ESP-IDF as `PROJECT_VER`. A tag with a prerelease suffix creates a GitHub
prerelease and leaves the public flasher on the latest stable release.

Annotate and push the tag to start the release workflow. The workflow runs bridge checks,
simulator tests, the privacy scan, and all four firmware builds on the tagged commit. The
firmware jobs build with the tag's version and produce the images used in the release.
Publishing waits for all of CI and the build provenance attestations.

```sh
git tag -a v0.2.0 -m 'AgentPebble 0.2.0'
git push origin v0.2.0
```

## Repository settings

- Add a tag ruleset targeting `v*`. Restrict tag creation to release maintainers and
  protect existing release tags from updates and deletion. Use separate rulesets if the
  maintainers who can create tags should also be subject to the update and deletion rules.
- Configure the `release` Actions environment with required reviewers and enable
  **Prevent self-review**. Under **Deployment branches and tags**, allow only `v*` tags.
  The publishing job requests this environment after CI and attestation succeed.

## Hardware images

| Image prefix | Board | Chip |
| --- | --- | --- |
| `ws_amoled_175c` | Waveshare ESP32-S3-Touch-AMOLED-1.75C | ESP32-S3 |
| `m5_cores3` | M5Stack CoreS3 SE | ESP32-S3 |
| `m5_core2` | M5Stack Core2 v1.0, AXP192 | ESP32 |
| `m5_core2_v11` | M5Stack Core2 v1.1, AXP2101 | ESP32 |

The M5 ports have been compile-tested. Check the Core2 revision on the board before choosing
an image. Each Core2 build verifies the power management chip before configuring its rails.
The ports support display, touch and power status. Audio, haptics, physical buttons and IMU
integration are pending.

The release workflow builds each image with ESP-IDF 5.5.2 and attaches these assets to
[GitHub Releases](https://github.com/gl0wa/agent-pebble/releases).

- `<board>-factory.bin` is a USB install image written at offset 0. ESP-IDF passes the generated
  flash arguments to esptool to merge the bootloader, partition table, initial OTA metadata and
  factory-slot app. The merged file also covers the NVS region, so back up the board before
  use and plan to provision it again.
- `<board>-ota.bin` is the app image for the matching board. On a provisioned device, upload it
  with `bridge/bin/pebble ota <device-or-host> --bin <board>-ota.bin`. This uses the bridge's LAN
  OTA path and preserves provisioning.
- `manifest.json` indexes the release's boards, image names and per-board manifests.
  `manifest-<board>.json` is the ESP Web Tools manifest. Board selection controls the manifest
  because several boards share a chip family.
- `SHA256SUMS` covers all binary and JSON assets. Download the assets to one directory and run
  `sha256sum --check --strict SHA256SUMS` on Linux or `shasum -a 256 -c SHA256SUMS` on macOS.

GitHub stores build provenance for the binary images, manifests and checksum file. Verify
a downloaded asset with the GitHub CLI. The signer workflow restriction ties the
attestation to the firmware release workflow.

```sh
gh attestation verify ws_amoled_175c-factory.bin --repo gl0wa/agent-pebble \
  --signer-workflow gl0wa/agent-pebble/.github/workflows/release.yml \
  --source-ref refs/tags/v0.2.0
```

Build the M5 images locally from `firmware/` with ESP-IDF 5.5.2 active. Use separate build
directories and build boards sequentially in a single checkout because the ESP-IDF component
manager shares `managed_components/` across them.

```sh
idf.py -DPEBBLE_BOARD=m5_cores3 -B build-m5_cores3 build
idf.py -DPEBBLE_BOARD=m5_core2 -B build-m5_core2 build
idf.py -DPEBBLE_BOARD=m5_core2 -B build-m5_core2_v11 \
  '-DSDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.m5_core2;sdkconfig.defaults.m5_core2_v11' build
```

CI runs the simulator's headless RGB565 goldens on Ubuntu with Clang, the same compiler family
used to generate the baseline on macOS. The comparison allows at most
0.15% of pixels to differ by more than 24 in any color channel to absorb rendering differences
between compilers. Failing runs upload the rendered and diff PNGs.

## Web flasher

In repository settings, configure GitHub Pages with **GitHub Actions** as the source.
Each stable release passes its exact tag to the Pages workflow. If the `github-pages`
environment restricts deployments, allow the `v*` tags or run **Deploy web flasher**
manually from an allowed branch and enter the exact release tag. The build validates
the release index and each board manifest, then requires a matching `SHA256SUMS` entry
for every manifest, factory image and OTA image. The flasher serves those files and its
vendored ESP Web Tools bundle from the Pages origin.

To update the vendor bundle, review the pinned dependencies in
[`web/package-lock.json`](../web/package-lock.json) and rebuild from the lockfile.
Material Web stays at 2.3.0 for ESP Web Tools 10.1.1 because it imports internal styles
whose paths newer versions no longer export. Update the license texts in
`web/vendor/LICENSES.txt` when the bundled dependencies change, then regenerate the hashes.

```sh
(cd web && npm ci && npm run vendor)
(cd web/vendor && shasum -a 256 -- install-button.js LICENSES.txt > SHA256SUMS)
```

In desktop Chrome or Edge, open the flasher over HTTPS, choose the exact board and select
**Connect and install**. Back up the original flash before starting. The factory image
overwrites provisioning even if you leave the full-chip erase option unchecked. When
installation finishes, close the flasher dialog and use **Set up Wi-Fi** for an ESP32-S3.
Then enroll over USB with the bridge CLI. On a Core2, use the CLI for both steps.
See [Browser Wi-Fi setup](provisioning.md#browser-wi-fi-setup).

Run `npm --prefix web test` for the USB line protocol tests. With Node.js 22 or newer and Chrome
installed, run `npm --prefix web run test:smoke` to exercise the page in headless Chrome over a
mocked serial port. Use `CHROME_BIN` to specify the Chrome executable and `PEBBLE_SCREENSHOTS`
to choose an output directory. Screenshots default to `agentpebble-web-wifi-screenshots` in the
system temporary directory.

## Release signing

ESP32-S3 release images (`ws_amoled_175c`, `m5_cores3`) are signed using ESP-IDF's update-only signed-app
verification with RSA-PSS-3072 (`CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT` and
`CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT`). No eFuses are burned. A device running a release image
accepts OTA updates only when they are signed with the same key. Moving a device between release and
developer keys, or recovering from a lost key, needs one USB flash.

- **Release key.** The key is the GitHub Actions secret `PEBBLE_RELEASE_SIGNING_KEY`. It is used only by the
  firmware build when `release: true`, and it never appears in the repository, logs, caches or artifacts.
- **Public key fingerprint.** SHA-256 of the DER SubjectPublicKeyInfo:
  `8b9c03802c890841feb3c3a6dc494829df987e30cb82890a03757ac03ffcbf72`. To verify a release image, run
  `espsecure.py signature_info_v2 <image>.bin`, which must show exactly one valid signature block, and compare the
  digest of its embedded public key with the fingerprint above.
- **Ordinary CI builds** sign with a throwaway key generated in each run. Those images can't be installed over OTA
  on devices running a release-signed or developer-signed app.
- **Developers** sign with a local key from `bridge/bin/pebble keys init`.
- **Key rotation or compromise:** generate a new key, update the secret and this fingerprint, publish a release,
  and reflash devices over USB.
- **The original ESP32** (`m5_core2*`) has no update-only RSA profile yet, so those images are unsigned.

Keep secure boot, flash encryption and eFuse-based anti-rollback disabled. USB reflashing remains
available for development and recovery.
