'use strict';
// SYNTHETIC transport fixtures shared by the runtime/inspector/UI tests; no game is contacted.
// Windows: real local named pipes with the production names.
// Linux/macOS: the Wine relay contract instead — a registry file in a temporary
// RUNNER_STUDIO_RUNTIME_DIR plus a loopback TCP listener that checks the
// "RUNNER-RELAY/1 <token> <channel>" header and hands the remaining bytes to the
// channel's server over a private Unix socket, so servers see exactly what a pipe
// server would. Closing a channel's server makes the relay refuse that channel.
const net = require('node:net');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { randomBytes } = require('node:crypto');

const WINDOWS = process.platform === 'win32';
let registry;
if (!WINDOWS) {
  registry = fs.mkdtempSync(path.join(process.env.TMPDIR || os.tmpdir(), 'runner-registry-'));
  process.env.RUNNER_STUDIO_RUNTIME_DIR = registry;
  process.on('exit', () => fs.rmSync(registry, { recursive: true, force: true }));
}
const PIPES = {
  snapshot: pid => `\\\\.\\pipe\\RunnerEditor-${pid}`,
  inspect: pid => `\\\\.\\pipe\\RunnerInspector-${pid}`,
  mutate: pid => `\\\\.\\pipe\\RunnerMutate-${pid}`,
  live: pid => `\\\\.\\pipe\\RunnerLive-${pid}`,
};
const listen = (server, target) => new Promise((resolve, reject) => server.once('error', reject).listen(target, resolve));
const close = server => new Promise(resolve => server.listening ? server.close(resolve) : resolve());

const relays = new Map(); // `${pid}:${scope}` -> relay state
const relayKey = (pid, scope) => `${pid}:${scope}`;
// Like one game process, every channel of a PID shares one relay and one registry entry unless a
// test passes an explicit prefix scope (to model the same Wine PID in another prefix).
const defaultScopes = new Map(); // pid -> generated scope
const defaultScope = pid => {
  if (!defaultScopes.has(pid)) defaultScopes.set(pid, randomBytes(16).toString('hex'));
  return defaultScopes.get(pid);
};
async function relayFor(pid, scope = defaultScope(pid)) {
  const key = relayKey(pid, scope);
  if (relays.has(key)) return relays.get(key);
  const state = { token: randomBytes(32).toString('hex'), scope, routes: new Map(), sockets: new Set(), connections: 0,
    file: null };
  state.file = path.join(registry, `RunnerEditor-${pid}-${state.scope}.json`);
  state.server = net.createServer(client => {
    state.connections++;
    state.sockets.add(client); client.on('close', () => state.sockets.delete(client)); client.on('error', () => {});
    let head = Buffer.alloc(0);
    const onData = chunk => {
      head = Buffer.concat([head, chunk]);
      const newline = head.indexOf(10);
      if (newline < 0) { if (head.length > 256) client.destroy(); return; }
      client.off('data', onData);
      client.pause(); // hold later chunks of a large request until the upstream pipe is connected
      const match = /^RUNNER-RELAY\/1 ([0-9a-f]{64}) (ping|snapshot|inspect|mutate|live)$/.exec(head.subarray(0, newline).toString());
      if (match && match[1] === state.token && match[2] === 'ping') {
        if (head.length !== newline + 1) return client.destroy();
        return client.end('RUNNER-RELAY/1 pong\n');
      }
      const route = match && match[1] === state.token && state.routes.get(match[2]);
      if (!route) return client.destroy();
      const upstream = net.createConnection(route);
      state.sockets.add(upstream); upstream.on('close', () => state.sockets.delete(upstream));
      upstream.on('error', () => client.destroy());
      client.once('close', () => upstream.destroy());
      upstream.once('connect', () => {
        const rest = head.subarray(newline + 1);
        if (rest.length) upstream.write(rest);
        client.pipe(upstream); upstream.pipe(client);
      });
    };
    client.on('data', onData);
  });
  relays.set(key, state);
  await listen(state.server, { host: '127.0.0.1', port: 0 });
  state.port = state.server.address().port;
  fs.writeFileSync(state.file, JSON.stringify({ protocol: 1, pid, scope: state.scope, port: state.port, token: state.token }));
  return state;
}
async function releaseRoute(pid, channel, expected) {
  const state = expected || relays.get(relayKey(pid, defaultScope(pid)));
  if (!state) return;
  const key = relayKey(pid, state.scope);
  if (relays.get(key) !== state) return;
  state.routes.delete(channel);
  if (state.routes.size) return;
  relays.delete(key);
  fs.rmSync(state.file, { force: true });
  for (const socket of state.sockets) socket.destroy();
  await close(state.server);
}

// Listen `server` as the given channel of `pid`. Resolves to relay details on Linux.
async function listenChannel(server, channel, pid, scope) {
  if (WINDOWS) { await listen(server, PIPES[channel](pid)); return {}; }
  const socketPath = path.join(registry, `${channel}-${pid}-${randomBytes(4).toString('hex')}.sock`);
  await listen(server, socketPath);
  const state = await relayFor(pid, scope);
  state.routes.set(channel, socketPath);
  server.once('close', () => { releaseRoute(pid, channel, state); });
  return { token: state.token, port: state.port, file: state.file, relay: state };
}

async function serve(channel, pid, handler, body, scope) {
  const sockets = new Set();
  const server = net.createServer(socket => {
    sockets.add(socket); socket.on('error', () => {});
    socket.on('close', () => sockets.delete(socket));
    handler(socket);
  });
  const details = await listenChannel(server, channel, pid, scope);
  try { return await body(details); }
  finally {
    for (const socket of sockets) socket.destroy();
    await close(server);
    await releaseRoute(pid, channel, details.relay);
  }
}
module.exports = { serve, listenChannel, registry, WINDOWS, PIPES };
