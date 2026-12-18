# A private route back to your bridge

For a phone hotspot, use a small always-on gateway with a reachable DNS name and Tailscale on
both the gateway and the computer running the bridge. You can also put the gateway on a travel
router or a Raspberry Pi on the same Wi-Fi as Pebble. That keeps the listener private, but the
gateway has to travel with you and the Wi-Fi must allow clients to talk to each other.

```text
Pebble on Wi-Fi ── TCP 8787 ── gateway ── private TCP 8790 ── enrolled bridge ── agents
└────────────────────────── TLS-PSK end to end ───────────────────┘
```

The ESP32 needs firmware 0.3.5 or later for automatic fallback. It uses ordinary Wi-Fi. A phone
running Tailscale usually does not route tethered clients onto its VPN. Never enter a tailnet-only
name on Pebble unless its network already routes that name and address.

| Backend | What you run | Gateway option |
|---|---|---|
| Tailscale | Two clients, with coordination managed by Tailscale | `--tailscale desk` |
| Headscale | Your coordination server and two compatible Tailscale clients | `--tailscale desk` |
| WireGuard | Your keys, peer routes and one reachable UDP endpoint | `--wireguard 10.77.0.2` |
| Reverse SSH | Your SSH server and an outbound tunnel from the bridge | `--ssh` |

## 1. Connect the two hosts

On the bridge machine, keep your current enrollment. From `bridge/`, run `npm ci && npm run build`
with Node 22 or later. For a service install, choose **one** backend below. To test in the
foreground instead, use `bin/pebble run --gateway-listen <address>` with the existing service stopped.
The ordinary device listener stays on 8787. The additional listener accepts v2 only and never
advertises itself. If the private interface is unavailable, the bridge keeps serving the LAN and
retries every 15 seconds.

### Tailscale or Headscale

Join both machines to the same network. For Headscale, use your own login server when registering
the clients. The gateway reads the local Tailscale daemon's peer list, so no coordination API key
is required. Select the bridge by its unique machine name, full tailnet DNS name or private IPv4.
The CLI never resolves a missing peer through public DNS.

Merge the [example access rule](../deploy/gateway/tailnet-policy.json) into the existing policy,
assign the two tags and check for broader grants. Limit the gateway to TCP 8790 on the bridge.
Keep the ordinary LAN port, T3, hooks and admin services inaccessible from the gateway.
Headscale operators can also run their own DERP relays if they want to control relay infrastructure.

```sh
bin/pebble service install --gateway-listen tailscale
```

Installation resolves the local IPv4 once. Reinstall after an address change. Restart the gateway
if its peer is replaced. Both hosts need the `tailscale` CLI accessible during setup, and the gateway
service needs permission to read `tailscale status --json`.

### WireGuard

Adapt the [edge](../deploy/gateway/wg-edge.conf.example) and
[bridge](../deploy/gateway/wg-bridge.conf.example) configurations outside the repo. Generate a
different keypair on each host with `wg genkey` and `wg pubkey`, exchange only public keys and
protect both files with mode 0600. Bring up the interfaces using your WireGuard client. The
example needs inbound UDP 51820 on the gateway, outbound UDP on the bridge and TCP 8790 from
10.77.0.1 to 10.77.0.2. No IP forwarding, subnet advertisement or exit node is required.
Check the routes with `wg show` and restrict traffic to the tunnel interface in the firewall.

```sh
bin/pebble service install --gateway-listen 10.77.0.2
```

### Reverse SSH

On the bridge host configure an SSH alias named `pebble-edge` for a dedicated account on the
gateway. Verify its host key independently and use a dedicated key. On the SSH server keep
`GatewayPorts no`, restrict the account to remote forwarding with `PermitListen 127.0.0.1:8790`
and disable shell sessions with `MaxSessions 0`. Run on the bridge machine:

```sh
bin/pebble service install --gateway-listen 127.0.0.1
ssh -NT -o ExitOnForwardFailure=yes -o ServerAliveInterval=20 -o ServerAliveCountMax=3 \
  -R 127.0.0.1:8790:127.0.0.1:8790 pebble-edge
```

For unattended Linux use, install [pebble-reverse.service](../deploy/gateway/pebble-reverse.service)
as a systemd user unit on the bridge instead of running SSH manually. The edge process connects
to the reverse listener on its own loopback interface. Keep both services in the same network namespace.

## 2. Start the gateway

Copy **only** the generated `bridge/dist/pebble-gateway.mjs` to the gateway. It uses Node built-ins,
requires no npm install on the edge and has no access to the bridge registry. You can also build
it separately with `npm run build:gateway` after installing build dependencies. For a LAN test
on the gateway, substitute its actual LAN address and the backend option from the table:

```sh
node pebble-gateway.mjs --listen 192.168.10.1 --tailscale desk
```

For a VPS, configure DNS with an IPv4 record and allow TCP 8787 to the gateway in the firewall.
Use a dedicated raw TCP port. TLS-terminating proxies cannot handle the device PSK session.
Wildcard and public address binds require explicit opt-in:

```sh
node pebble-gateway.mjs --listen 0.0.0.0 --public --tailscale desk
```

The default bind is loopback. A private bind can still be public through cloud NAT or port
forwarding. Review those rules separately. Restrict source networks where practical. The gateway
limits new connections to 30 per minute and eight concurrent per source, with 64 overall. It
rejects plaintext, has a five-second initial connection deadline and closes idle streams after
90 seconds. These limits are shared on carrier NAT and do not replace upstream abuse protection.
The bridge admits four simultaneous handshakes per gateway address. The gateway can observe
timing, traffic volume and TLS PSK identities. It cannot decrypt tasks or voice.

For Linux, put the bundle in `/opt/pebble/`, copy
[the configuration](../deploy/gateway/pebble-gateway.conf) to `/etc/pebble-gateway.conf` and edit
the single active line. Install [the service](../deploy/gateway/pebble-gateway.service) in
`/etc/systemd/system/`. Verify the Node path and run `systemctl daemon-reload` followed by
`systemctl enable --now pebble-gateway`. The service restarts after failure.

## 3. Test, then enable automatic fallback

Use the gateway's **device-facing** DNS name or LAN IP. First force the gateway route so local
discovery cannot hide a failure. From the bridge directory with the device attached over USB:

```sh
bin/pebble provision --port <tty> --bridge edge.example:8787
bin/pebble devices
```

Check for `connected: true` and `viaGateway: true` and a live snapshot on the screen. The gateway
address is excluded from automatic device management. OTA, info and reboot still require a
direct route to the device or local discovery. Do not expose the device's HTTP port.

```sh
bin/pebble provision --port <tty> --bridge auto+edge.example:8787
```

Now test with the [saved phone hotspot](provisioning.md#home-and-hotspot) away from the LAN.
A sleeping bridge host still interrupts live updates. For phone-only use, keep the enrolled bridge
and the agents available on an always-on machine.

To undo the setup, provision `--bridge auto`, stop the gateway and any reverse tunnel, remove
the firewall rule and reinstall the bridge service without `--gateway-listen`. Enrollment stays intact.
