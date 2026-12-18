# Take Pebble off the desk

The USB cable provides power and setup. Live updates always use 2.4 GHz Wi-Fi. A laptop can reach
the same network over dock Ethernet or Wi-Fi. Your Pebble needs a charged battery or another power
source when you unplug it.

## At home

1. [Enroll once](provisioning.md) and leave the bridge address on `auto`. Install the
   [bridge service](../bridge/README.md) on the computer running your agents.
2. In web setup, connect over USB and select **Add or update a saved network**. Enter the phone
   hotspot name and password. Enable 2.4 GHz compatibility on the phone. This keeps home Wi-Fi.
3. At the desk, let the phone hotspot turn off. When you leave, enable it and join the laptop to it
   too. Pebble tries the other saved network when the first becomes unavailable. On return, turn
   off the hotspot or restart Pebble to prefer home again.

The bridge republishes discovery when the host changes IPv4 interfaces. The device tries local
addresses first and checks the enrolled identity before going live. A dock change may take a
keepalive timeout (45 seconds) plus discovery and retries. Switching network does not rotate keys.

## Away from the laptop

For a private path through Tailscale, Headscale, WireGuard or reverse SSH, follow the
[device gateway guide](gateway.md). It keeps the bridge behind your firewall and uses a separate
v2 listener so the relay address is never mistaken for a device management address.

For use with just a phone hotspot, run the bridge and agents on an always-on machine, or keep the
laptop awake and forward its device port. Pair with the bridge that will serve the device. A second
installation with fresh keys cannot take over an existing pairing. A sleeping computer cannot
produce fresh activity.

Use a reachable DNS name pointing at the bridge or a **raw TCP** forwarder. For a custom alternative, on a
self-hosted edge machine with HAProxy and a private route to the bridge, add this to a configuration
with standard global and defaults sections. Replace the documentation address with the private
bridge address. Enable the private bridge listener on TCP 8790 as described in the gateway guide.
Use a dedicated port and restrict ingress to trusted networks where possible.

```haproxy
frontend pebble_devices
    mode tcp
    bind :8787
    timeout client 90s
    default_backend pebble_bridge

backend pebble_bridge
    mode tcp
    timeout connect 5s
    timeout server 90s
    server bridge 192.0.2.10:8790
```

Leave TLS termination to the bridge. The device uses TLS 1.2 PSK. A normal HTTPS reverse proxy or
CDN that terminates TLS cannot authenticate this stream. Keep host management, T3, the hook listener
and the device HTTP API private. Never expose legacy v1. A forwarder sees connection metadata.
Monitor connection limits and traffic before allowing Internet access.

On firmware 0.3.5 or later, set the address over USB from the bridge directory. Replace the example
DNS name and port. The first command prefers local discovery and falls back to the routed address.
The second restores local-only discovery. Neither changes Wi-Fi passwords or enrollment.

```sh
bin/pebble provision --port <tty> --bridge auto+pebble.example:8787
bin/pebble provision --port <tty> --bridge auto
```

For a hosted-only deployment, use `pebble.example:8787` without `auto+`. Test from a separate network
before travelling. Look for **Live** and a current task. A captive portal requires a browser and
hotspots can block connections between clients. Use a personal hotspot and the routed address if
local discovery or peer traffic is blocked.

## What the screen means

| Screen | What to check |
|---|---|
| No Wi-Fi | Check power, 2.4 GHz, hotspot availability and the saved password. |
| Finding bridge or Connecting | Check the bridge service, firewall, LAN isolation and routed address. Keep the existing pairing. |
| Check pairing | Check that the reachable endpoint is the enrolled bridge. Re-enroll only if the keys no longer match. |
| Syncing | The device is waiting for a full snapshot before enabling actions. |
| Last known | Cached tasks and quotas are read-only. Pending actions are never replayed after a disconnect. |

For a repeatable field check, unplug the dock while a task runs, switch the laptop to the hotspot,
then restart the bridge. Confirm the screen returns to live data each time and a stale approval
cannot be submitted. Power-cycle once to check saved credentials. A cold boot has no cached tasks.
