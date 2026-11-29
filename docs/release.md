# Releasing AgentPebble

Firmware releases use SemVer tags such as `v0.2.0` and `v0.3.0-rc.1`. Keep
`firmware/version.txt` in sync for local builds. The tag workflow passes the version without
the `v` prefix to ESP-IDF as `PROJECT_VER`. A tag with a prerelease suffix creates a GitHub
prerelease and leaves the public flasher on the latest stable release.

Run CI on the commit you intend to tag. Annotate and push the tag to start the release workflow.

```sh
git tag -a v0.2.0 -m 'AgentPebble 0.2.0'
git push origin v0.2.0
```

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
  `sha256sum --check --ignore-missing SHA256SUMS` on Linux. On macOS, compare the selected file
  with its entry using `shasum -a 256 <file>`.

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
Stable releases run the Pages workflow after the release assets are available. If the
`github-pages` environment restricts deployments, allow the `v*` tags or run
**Deploy web flasher** manually from an allowed branch. The deployment uses the latest stable
release, checks the files against `SHA256SUMS`, and serves the manifests and factory images from
the same Pages origin.

In desktop Chrome or Edge, open the flasher over HTTPS, choose the exact board and select
**Connect and install**. Back up the original flash before starting. The factory image
overwrites provisioning even if you leave the full-chip erase option unchecked. When
installation finishes, close the browser's serial session and run `pebble provision` over USB.
See the [bridge commands](../bridge/README.md#commands).

## Planned signing

The release workflow currently produces unsigned images. Checksums identify the artifacts and
detect corruption. For signed OTA, configure ESP-IDF's signed-app verification without secure
boot (`CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT` and
`CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT`) after verifying the signing configuration
on these targets. The release build will carry the public verification material, and a
restricted release job will use an app signing key from a GitHub Actions environment secret.
The factory and app-only OTA images will contain the same signed application. Protect the
signing environment and tag permissions. Never put the private key in the repository, logs,
cache or artifacts.

Keep secure boot, flash encryption and eFuse-based anti-rollback disabled. The eventual
signature check covers OTA. USB reflashing remains available for development and recovery.
