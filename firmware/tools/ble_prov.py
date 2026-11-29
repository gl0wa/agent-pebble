#!/usr/bin/env python3
# BLE provisioning client for AgentPebble, built on ESP-IDF's esp_prov modules (BLE through bleak).
# SPDX-License-Identifier: MIT
"""Drive a BLE provisioning session from a host that already holds the device token.

It reads the PIN from the authenticated GET /info (ble.pin), opens a security-1 session, sends the
bridge settings to the custom endpoint `pebble-token`, and optionally Wi-Fi credentials through
`prov-config`. It never prints the token, the PIN or the Wi-Fi password.

Environment (secrets come from files, never from the command line):
  IDF_PATH            ESP-IDF checkout (for tools/esp_prov)
  PEBBLE_DEV          device IP or host name (required)
  PEBBLE_TOKEN_FILE   file holding the 64-hex device token (required)
  PEBBLE_BRIDGE       bridge setting to send: "auto" or host:port (default: keep the device's value)
  PEBBLE_WIFI_ENV     file with WIFI_SSID=… and WIFI_PASS=… lines (needed for --wifi)

Flags:
  --trigger   POST /provision/ble first (the device reboots into provisioning)
  --wifi      also send Wi-Fi credentials and wait until the device joins the network
  --checks    also send two invalid pebble-token payloads and print the rejections
"""
import asyncio
import json
import os
import sys
import time
import urllib.request


def env(name, required=True):
    v = os.environ.get(name)
    if required and not v:
        raise SystemExit(f'set {name} (see --help)')
    return v


if '--help' in sys.argv or '-h' in sys.argv:
    print(__doc__)
    sys.exit(0)

DEV = env('PEBBLE_DEV')
with open(env('PEBBLE_TOKEN_FILE')) as f:
    TOKEN = f.read().strip()
sys.path.insert(0, os.path.join(env('IDF_PATH'), 'tools', 'esp_prov'))
import esp_prov  # noqa: E402


def http(path, method='GET'):
    req = urllib.request.Request(f'http://{DEV}{path}', method=method,
                                 headers={'Authorization': 'Bearer ' + TOKEN})
    with urllib.request.urlopen(req, timeout=5) as r:
        return json.loads(r.read())


def info():
    d = http('/info')
    ble = dict(d.get('ble', {}))
    pin = ble.pop('pin', None)
    keep = ('device', 'uptime', 'wifi', 'heap', 'heap_min', 'bridge', 'bridge_connected')
    return {k: d.get(k) for k in keep}, ble, pin


def wait_for(pred, timeout, what):
    t0 = time.time()
    while time.time() - t0 < timeout:
        try:
            state = info()
            if pred(*state):
                return state
        except OSError:
            pass  # rebooting
        time.sleep(2)
    raise SystemExit(f'timed out waiting for {what}')


def wifi_credentials():
    vals = {}
    with open(env('PEBBLE_WIFI_ENV')) as f:
        for line in f:
            if '=' in line:
                k, v = line.rstrip('\n').split('=', 1)
                vals[k.strip()] = v.strip().strip('"\'')
    return vals['WIFI_SSID'], vals['WIFI_PASS']


async def send_token_endpoint(tp, sec, obj):
    req = sec.encrypt_data(json.dumps(obj).encode()).decode('latin-1')
    resp = await tp.send_data('pebble-token', req)
    return json.loads(sec.decrypt_data(resp.encode('latin-1')))


async def main():
    if '--trigger' in sys.argv:
        print('POST /provision/ble:', http('/provision/ble', 'POST'))
        time.sleep(5)
    dev, ble, pin = wait_for(lambda d, b, p: b.get('state') == 'active' and p, 90, 'BLE provisioning')
    print('device (BLE active):', dev, ble)
    bridge = os.environ.get('PEBBLE_BRIDGE') or dev['bridge']

    tp = await esp_prov.get_transport('ble', 'PROV_' + dev['device'])
    if tp is None:
        raise SystemExit('BLE connect failed (Bluetooth permission for this terminal?)')
    print('proto-ver:', await esp_prov.get_version(tp))
    sec = esp_prov.get_security(1, None, None, None, pin)
    if not await esp_prov.establish_session(tp, sec):
        raise SystemExit('session failed (wrong PIN?)')
    print('session: ok')
    if '--checks' in sys.argv:
        print('pebble-token with Wi-Fi fields:', await send_token_endpoint(tp, sec, {'wifi_ssid': 'x'}))
        print('pebble-token with a bad token:', await send_token_endpoint(tp, sec, {'token': 'abc'}))
    print('pebble-token:', await send_token_endpoint(tp, sec, {'token': TOKEN, 'bridge': bridge}))
    if '--wifi' in sys.argv:
        ssid, password = wifi_credentials()
        print('prov-config set:', await esp_prov.send_wifi_config(tp, sec, ssid, password))
        print('prov-config apply:', await esp_prov.apply_wifi_config(tp, sec))
        print('Wi-Fi connected:', await esp_prov.wait_wifi_connected(tp, sec))
    try:
        await tp.disconnect()
    except Exception:
        pass
    if '--wifi' in sys.argv:
        dev, ble, _ = wait_for(lambda d, b, p: b.get('state') == 'off' and d['bridge_connected'], 120,
                               'the bridge connection')
        print('after provisioning:', dev, ble)
    else:
        print('session left open: the device stops BLE after its 10-minute timeout')


asyncio.run(main())
