// Minimal stand-in for the bridge's device WebSocket server, for firmware bring-up.
// Usage (from the repo root, after `cd bridge && npm install`):
//   node firmware/tools/ws_test_server.mjs --token-file <file> [--port 8787] [--tasks 3] [--attention]
// Advertise it so the device finds it with bridge "auto" (macOS):
//   dns-sd -R pebbletest _agentpebble._tcp local 8787 v=1 path=/device
// Prints every frame the device sends. Uses invented data only.
// SPDX-License-Identifier: MIT
import { createRequire } from 'node:module';
import { readFileSync } from 'node:fs';
import { parseArgs } from 'node:util';

const require = createRequire(new URL('../../bridge/package.json', import.meta.url));
const { WebSocketServer } = require('ws');

const { values: opt } = parseArgs({
  options: {
    'token-file': { type: 'string' },
    port: { type: 'string', default: '8787' },
    tasks: { type: 'string', default: '3' },
    attention: { type: 'boolean', default: false },
  },
});
if (!opt['token-file']) throw new Error('--token-file is required');
const token = readFileSync(opt['token-file'], 'utf8').trim();
const now = () => Math.floor(Date.now() / 1000);
const log = (...a) => console.log(new Date().toISOString(), ...a);

const wss = new WebSocketServer({
  port: +opt.port,
  path: '/device',
  verifyClient: (info, cb) => {
    const ok = info.req.headers.authorization === `Bearer ${token}`;
    log('connect attempt, auth', ok ? 'ok' : 'REJECTED (401)');
    ok ? cb(true) : cb(false, 401, 'Unauthorized');
  },
});

wss.on('connection', (ws) => {
  ws.on('message', (m) => log('device:', m.toString().slice(0, 300)));
  ws.send(JSON.stringify({ t: 'hello', v: 1, bridge: 'ws-test', now: now(),
    envs: [{ id: 'mac', name: 'Test', kind: 't3', online: true }] }));
  const tasks = [];
  for (let i = 0; i < +opt.tasks; i++) {
    tasks.push({ id: `t_${i}`, env: 'mac', project: `demo-project-${i}`,
      title: `Invented task number ${i} with a fairly long title`,
      phase: opt.attention && i === 0 ? 'waiting_approval' : 'running',
      provider: 'claude', model: 'Opus', started: now() - 600 });
  }
  const state = JSON.stringify({ t: 'state', seq: 1, tasks, envs: [],
    quotas: [{ provider: 'claude', label: 'Claude', status: 'ok', checked: now(),
      windows: [{ kind: 'session', label: '5h', used: 62, resets: now() + 3600 }] }] });
  log(`sent state, ${state.length} bytes`);
  ws.send(state);
  const ping = setInterval(() => ws.send(JSON.stringify({ t: 'ping', now: now() })), 15000);
  ws.on('close', () => { clearInterval(ping); log('closed'); });
});
log(`listening on :${opt.port}/device`);
