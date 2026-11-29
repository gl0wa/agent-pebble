# Security

## Report a vulnerability

Use [GitHub private vulnerability reporting](https://github.com/gl0wa/agent-pebble/security/advisories/new)
to send the maintainers the affected version, expected impact and steps to reproduce. Keep
vulnerability details and credentials out of public issues and pull requests.

## Security model

- Orchestrator credentials stay on the bridge host. The device receives display data over a
  WebSocket, and a per-device bearer token authenticates its requests. USB provisioning transfers
  the Wi-Fi settings and device token. Remove a device from the bridge's registry to revoke its
  access to the bridge.
- The device WebSocket and development OTA endpoint use plaintext on the LAN. Use a trusted
  network. Physical access to the device can expose provisioning data stored in flash.
- Current releases are unsigned. OTA rollback can recover from an unconfirmed update.
  Secure boot and flash encryption are disabled so developers can reflash hardware over USB.
  See the planned app signing approach in [the release guide](docs/release.md#planned-signing).
