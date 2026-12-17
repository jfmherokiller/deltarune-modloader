'use strict';
const net = require('node:net');
const scalar = require('../ui/scalar-format.js');
const MAX_AGE_MS = 3000;
function validate(value, pid) {
  const integer = n => Number.isSafeInteger(n) && n >= 0;
  if (!value || Array.isArray(value) || value.protocol !== 1 || value.pid !== pid ||
      !(value.room === null || (typeof value.room === 'string' && Buffer.byteLength(value.room) <= 512)) ||
      !integer(value.events)) {
    throw new Error('Invalid runtime snapshot protocol/schema');
  }
  if (!value.capabilities || value.capabilities.inspect !== true || value.capabilities.liveCode !== false || value.capabilities.liveAssets !== false) {
    throw new Error('Invalid runtime snapshot capabilities');
  }
  for (const flag of ['inspectVariables', 'writeScalars', 'writeBuiltins'])
    if (value.capabilities[flag] !== undefined && typeof value.capabilities[flag] !== 'boolean') throw new Error('Invalid runtime snapshot capabilities');
  if (value.scripts !== undefined && (!Array.isArray(value.scripts) || value.scripts.length > 48 || value.scripts.some(script => !script || typeof script !== 'object' || Array.isArray(script) ||
    typeof script.name !== 'string' || Buffer.byteLength(script.name) > 128 || !Number.isSafeInteger(script.calls) || script.calls < 0 ||
    !Number.isSafeInteger(script.address) || script.address < 0))) throw new Error('Invalid runtime script counts');
  if (value.runnerType !== undefined && !['vm', 'yyc', 'unknown'].includes(value.runnerType)) {
    throw new Error('Invalid runtime snapshot runnerType');
  }
  if (!integer(value.ageMs) || value.ageMs > MAX_AGE_MS) throw new Error('Runtime snapshot is stale or missing monotonic age');
  if (value.sampledAt !== undefined && (!integer(value.sampledAt) || value.sampledAt === 0 || Date.now() - value.sampledAt > MAX_AGE_MS || value.sampledAt - Date.now() > 1000)) {
    throw new Error('Runtime snapshot timestamp is missing, stale, or in the future');
  }
  return value;
}
const MAX_MESSAGE_BYTES = 4096;
const TIMEOUT_MS = 1200;
function validPid(pid) { return Number.isInteger(pid) && pid > 0 && pid <= 0xffffffff; }
function pipeFor(pid) { return `\\\\.\\pipe\\RunnerEditor-${pid}`; }
const CHANNEL_PIPES = { snapshot: pipeFor, inspect: pid => `\\\\.\\pipe\\RunnerInspector-${pid}`,
  mutate: pid => `\\\\.\\pipe\\RunnerMutate-${pid}` };
// Linux/macOS: the game runs under Wine/Proton, whose named pipes are invisible to native
// processes. RunnerEditor.dll then also listens on 127.0.0.1 and publishes
// RunnerEditor-<pid>.json {protocol, pid, port, token} in this directory (see runtime/README.md).
function registryDir() {
  const os = require('node:os');
  const path = require('node:path');
  if (process.env.RUNNER_STUDIO_RUNTIME_DIR) return process.env.RUNNER_STUDIO_RUNTIME_DIR;
  // Same order as TcpRelay.cpp. Not XDG_RUNTIME_DIR: Proton's container has a private one.
  if (process.env.XDG_CACHE_HOME) return path.join(process.env.XDG_CACHE_HOME, 'runner-studio');
  return path.join(os.homedir(), '.cache', 'runner-studio');
}
const REGISTRY_NAME = /^RunnerEditor-([1-9][0-9]{0,9})\.json$/;
async function registryEntry(pid) {
  const fs = require('node:fs/promises');
  const path = require('node:path');
  const file = path.join(registryDir(), `RunnerEditor-${pid}.json`);
  let value;
  try {
    const handle = await fs.open(file, 'r');
    try {
      const stat = await handle.stat();
      if (!stat.isFile() || stat.size > 512) throw new Error('Runtime registry entry is invalid');
      value = JSON.parse(await handle.readFile('utf8'));
    } finally { await handle.close(); }
  } catch (error) {
    if (error.code === 'ENOENT') throw Object.assign(new Error(`No runtime registered for PID ${pid}`), { code: 'ENOENT' });
    throw error;
  }
  if (!value || typeof value !== 'object' || Array.isArray(value) || value.protocol !== 1 || value.pid !== pid ||
      !Number.isInteger(value.port) || value.port < 1 || value.port > 65535 ||
      typeof value.token !== 'string' || !/^[0-9a-f]{64}$/.test(value.token) ||
      (value.unixPid !== undefined && (!Number.isInteger(value.unixPid) || value.unixPid < 1)) ||
      (value.unixStart !== undefined && (typeof value.unixStart !== 'string' || !/^[0-9]{1,20}$/.test(value.unixStart))))
    throw new Error('Runtime registry entry is invalid');
  return { file, port: value.port, token: value.token, unixPid: value.unixPid, unixStart: value.unixStart };
}
// True/false when the entry names its Unix process (pid + start time), null when it does not.
async function processAlive(entry) {
  if (entry.unixPid === undefined || process.platform !== 'linux') return null;
  try {
    const stat = await require('node:fs/promises').readFile(`/proc/${entry.unixPid}/stat`, 'utf8');
    const fields = stat.slice(stat.lastIndexOf(')') + 2).split(' ');
    if (entry.unixStart !== undefined && fields[19] !== entry.unixStart) return false; // field 22 overall
  } catch { return false; }
  // Under Proton the DLL's read of /proc/self/stat is served by wineserver, so the entry names
  // wineserver, which outlives every chapter process of the prefix (and keeps their listening
  // sockets open). Such an identity proves nothing about the game process itself.
  try {
    const comm = (await require('node:fs/promises').readFile(`/proc/${entry.unixPid}/comm`, 'utf8')).trim();
    if (comm === 'wineserver') return null;
  } catch { return false; }
  return true;
}
// True when the bridge answers a snapshot request at all (any age), within the usual deadline.
async function answers(pid) {
  try { await readFrame(pid, 'snapshot', MAX_MESSAGE_BYTES, value => value); return true; } catch { return false; }
}
async function snapshot(pid) {
  return readFrame(pid, 'snapshot', MAX_MESSAGE_BYTES, value => validate(value, pid));
}
async function inspect(pid, query) {
  if (!query || Array.isArray(query) || typeof query !== 'object' ||
      !['globals', 'instances', 'instance'].includes(query.kind)) throw new TypeError('Invalid inspector query kind');
  const allowed = query.kind === 'instance' ? ['kind', 'offset', 'instanceId'] : ['kind', 'offset'];
  if (Object.keys(query).some(key => !allowed.includes(key))) throw new TypeError('Unknown inspector query field');
  const offset = query.offset === undefined ? 0 : query.offset;
  if (!Number.isInteger(offset) || offset < 0 || offset > 1000000) throw new TypeError('Invalid inspector offset');
  if (query.kind === 'instance' && (!Number.isInteger(query.instanceId) || query.instanceId < 0 || query.instanceId > 2147483647))
    throw new TypeError('Invalid inspector instance ID');
  const command = query.kind === 'instance' ? `instance ${query.instanceId}` : query.kind;
  return readFrame(pid, 'inspect', 65536,
    value => validateInspector(value, pid, query.kind, query.instanceId ?? null, offset), `${command} ${offset}\n`);
}
function validateInspector(value, pid, kind, target, offset) {
  const string = (text, max = 512) => typeof text === 'string' && Buffer.byteLength(text) <= max;
  const integer = n => Number.isSafeInteger(n) && n >= 0;
  const object = item => item && typeof item === 'object' && !Array.isArray(item);
  if (!object(value) || value.protocol !== 2 || value.pid !== pid || value.kind !== kind ||
      value.target !== target || value.offset !== offset || !(value.room === null || string(value.room)) ||
      !Array.isArray(value.items) || value.items.length > 64 || typeof value.hasMore !== 'boolean' ||
      (value.hasMore && value.items.length === 0) || !(value.error === null || string(value.error)) ||
      (value.error !== null && (value.items.length !== 0 || value.hasMore)))
    throw new Error('Invalid inspector page protocol/schema');
  if (!integer(value.ageMs) || value.ageMs > MAX_AGE_MS || !integer(value.sampledAt) ||
      value.sampledAt === 0 || Date.now() - value.sampledAt > MAX_AGE_MS || value.sampledAt - Date.now() > 1000)
    throw new Error('Inspector page timestamp is missing or stale');
  const seen = new Set();
  for (const item of value.items) {
    if (!object(item)) throw new Error('Invalid inspector row');
    const valid = kind === 'instances'
      ? integer(item.id) && item.id <= 2147483647 && string(item.object)
      : string(item.name) && string(item.type, 64) && string(item.value) && typeof item.readOnly === 'boolean' &&
        ['dynamic', 'builtin'].includes(item.source) && (item.reason === undefined || (item.readOnly && string(item.reason))) &&
        (item.readOnly || scalar.writableType(item.type));
    const key = kind === 'instances' ? item.id : item.name;
    if (!valid || seen.has(key)) throw new Error('Invalid or duplicate inspector row');
    seen.add(key);
  }
  return value;
}
async function readFrame(pid, channel, maxBytes, validateFrame, request) {
  if (!validPid(pid)) throw new TypeError('PID must be an integer between 1 and 4294967295');
  const started = performance.now();
  let target, preamble = '';
  if (process.platform === 'win32') target = CHANNEL_PIPES[channel](pid);
  else {
    const entry = await registryEntry(pid);
    if (await processAlive(entry) === false) throw new Error(`Runtime for PID ${pid} has exited`);
    target = { host: '127.0.0.1', port: entry.port };
    preamble = `RUNNER-RELAY/1 ${entry.token} ${channel}\n`;
  }
  return new Promise((resolve, reject) => {
    const socket = net.createConnection(target);
    if (preamble || request !== undefined) socket.once('connect', () => socket.write(preamble + (request ?? '')));
    let data = Buffer.alloc(0);
    let settled = false;
    const timer = setTimeout(() => finish(new Error('Runtime snapshot timed out')),
      Math.max(0, TIMEOUT_MS - (performance.now() - started)));
    function finish(error, value) {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      socket.destroy();
      if (error) reject(error); else resolve(value);
    }
    socket.on('error', error => finish(error));
    socket.on('end', () => finish(new Error('Runtime snapshot ended without a newline')));
    socket.on('close', () => finish(new Error('Runtime snapshot connection closed')));
    socket.on('data', chunk => {
      if (settled) return;
      if (data.length + chunk.length > maxBytes) return finish(new Error('Runtime snapshot exceeds message size limit'));
      data = Buffer.concat([data, chunk]);
      const newline = data.indexOf(10);
      if (newline < 0) return;
      try {
        const text = new TextDecoder('utf-8', { fatal: true }).decode(data.subarray(0, newline));
        const value = validateFrame(JSON.parse(text));
        if (value.ageMs !== undefined && value.ageMs + performance.now() - started > MAX_AGE_MS) throw new Error('Runtime snapshot became stale in transit');
        finish(null, value);
      } catch (error) { finish(error); }
    });
  });
}
// ---- Tier B scalar writes (ROADMAP 13, LIVE_INSPECTOR_PLAN.md) ----------------------------
// A separate "mutate" channel: session handshake (process nonce), then one guarded write per
// connection. The runner re-resolves the target, checks the expected value, writes, and reads
// back on the same game-thread turn. Writes are never retried blindly: a missing or "unknown"
// reply is reconciled with a status query for the same request ID.
const MUTATE_MAX_BYTES = 4096;
const NONCE = /^[0-9a-f]{32}$/;
const REQUEST_ID = /^[A-Za-z0-9-]{1,64}$/;
// Same grammar as ScalarWrite.cpp: '=' prefix, percent-encoding outside [A-Za-z0-9._~-].
function mutateField(text) {
  let out = '=';
  for (const byte of Buffer.from(text, 'utf8')) {
    const c = String.fromCharCode(byte);
    out += /[A-Za-z0-9._~-]/.test(c) ? c : `%${byte.toString(16).toUpperCase().padStart(2, '0')}`;
  }
  return out;
}
const boundedText = (text, max = 512) => typeof text === 'string' && Buffer.byteLength(text) <= max;
function validateSession(value, pid) {
  if (!value || typeof value !== 'object' || Array.isArray(value) || value.protocol !== 3 || value.pid !== pid || value.op !== 'session' ||
      !(value.nonce === null || NONCE.test(value.nonce)) || !['vm', 'yyc', 'unknown'].includes(value.runnerType) ||
      typeof value.writeScalars !== 'boolean' || typeof value.writeBuiltins !== 'boolean' ||
      !(value.error === null || boundedText(value.error)))
    throw new Error('Invalid write session protocol/schema');
  return value;
}
async function session(pid) {
  return readFrame(pid, 'mutate', MUTATE_MAX_BYTES, value => validateSession(value, pid), 'session\n');
}
function validateWriteReply(value, pid, requestId, ops) {
  const typed = v => v === null || (v && typeof v === 'object' && !Array.isArray(v) && boundedText(v.type, 64) && boundedText(v.value));
  if (!value || typeof value !== 'object' || Array.isArray(value) || value.protocol !== 3 || value.pid !== pid ||
      !ops.includes(value.op) || value.request !== requestId || !['applied', 'rejected', 'unknown'].includes(value.outcome) ||
      !(value.code === null || boundedText(value.code, 32)) || typeof value.duplicate !== 'boolean' || typeof value.matches !== 'boolean' ||
      !typed(value.before) || !typed(value.after) || !(value.backend === null || boundedText(value.backend, 64)) ||
      !(value.room === null || boundedText(value.room)) || !(value.error === null || boundedText(value.error)) ||
      (value.outcome === 'applied' && value.error !== null && value.code !== 'readback'))
    throw new Error('Invalid write reply protocol/schema');
  return value;
}
// field: {room, target ('global' | instance id), object ('' for globals), source, name, type, expected, value}
function writeLine(nonce, requestId, field) {
  if (!field || typeof field !== 'object' || Array.isArray(field)) throw new TypeError('Invalid write field');
  const allowed = ['room', 'target', 'object', 'source', 'name', 'type', 'expected', 'value'];
  if (Object.keys(field).some(key => !allowed.includes(key))) throw new TypeError('Unknown write field');
  if (typeof nonce !== 'string' || !NONCE.test(nonce)) throw new TypeError('Invalid write session');
  if (typeof requestId !== 'string' || !REQUEST_ID.test(requestId)) throw new TypeError('Invalid write request ID');
  const text = (value, max) => boundedText(value, max) && !value.includes('\0');
  if (!text(field.room) || !text(field.expected) || !text(field.name, 256) || field.name === '') throw new TypeError('Invalid write field text');
  const global = field.target === 'global';
  if (!global && (!Number.isInteger(field.target) || field.target < 0 || field.target > 2147483647)) throw new TypeError('Invalid write target');
  if (global ? field.object !== '' : !text(field.object) || field.object === '') throw new TypeError('Invalid write target object');
  if (!['dynamic', 'builtin'].includes(field.source) || (global && field.source === 'builtin')) throw new TypeError('Invalid write source');
  if (!scalar.writableType(field.type)) throw new TypeError('Type is read-only');
  const invalid = scalar.validate(field.type, field.value);
  if (invalid) throw new TypeError(invalid);
  const line = `write ${nonce} ${requestId} ${mutateField(field.room)} ${global ? 'global' : field.target} ${mutateField(field.object)} ` +
    `${field.source} ${mutateField(field.name)} ${field.type} ${mutateField(field.expected)} ${mutateField(field.value)}\n`;
  if (Buffer.byteLength(line) > 2048) throw new TypeError('Write request is too large');
  return line;
}
async function writeStatus(pid, nonce, requestId) {
  if (typeof nonce !== 'string' || !NONCE.test(nonce) || typeof requestId !== 'string' || !REQUEST_ID.test(requestId))
    throw new TypeError('Invalid write status query');
  return readFrame(pid, 'mutate', MUTATE_MAX_BYTES, value => validateWriteReply(value, pid, requestId, ['status']), `status ${nonce} ${requestId}\n`);
}
// Resolves to the runner's verdict. Invalid input throws TypeError before anything is sent.
// Transport failures and "unknown" replies never resend the write: they ask for its status.
async function writeScalar(pid, nonce, field, requestId = require('node:crypto').randomUUID()) {
  const line = writeLine(nonce, requestId, field);
  if (!validPid(pid)) throw new TypeError('PID must be an integer between 1 and 4294967295');
  let first, failure;
  try { first = await readFrame(pid, 'mutate', MUTATE_MAX_BYTES, value => validateWriteReply(value, pid, requestId, ['write']), line); }
  catch (error) { failure = error; }
  if (first && first.outcome !== 'unknown') return first;
  try {
    const status = await writeStatus(pid, nonce, requestId);
    if (status.outcome === 'unknown' && status.code === 'notFound')
      return { ...status, op: 'write', outcome: 'rejected', code: 'notDelivered', error: 'The write never reached the game thread; nothing was written.' };
    if (status.outcome !== 'unknown') return { ...status, op: 'write', reconciled: true };
  } catch { /* the outcome stays unknown */ }
  const reason = failure ? failure.message : first.error;
  return { protocol: 3, pid, op: 'write', request: requestId, outcome: 'unknown', code: 'transport', duplicate: false,
    before: null, after: null, matches: false, backend: null, room: null,
    error: `No confirmed result (${reason}). The write may or may not have happened; refresh to see the current value.` };
}
// Registry entries outlive a crashed game. Drop those whose port no longer accepts.
function listening(port) {
  return new Promise(resolve => {
    const socket = net.createConnection({ host: '127.0.0.1', port });
    const done = alive => { socket.destroy(); resolve(alive); };
    socket.setTimeout(300, () => done(true)); // busy, not dead
    socket.once('connect', () => done(true));
    socket.once('error', error => done(error.code !== 'ECONNREFUSED'));
  });
}
async function discoverRegistry() {
  const fs = require('node:fs/promises');
  const path = require('node:path');
  let names;
  try { names = await fs.readdir(registryDir()); }
  catch (error) { if (error.code === 'ENOENT') return []; throw error; }
  const pids = [...new Set(names.map(name => REGISTRY_NAME.exec(name)).filter(Boolean)
    .map(match => Number(match[1])).filter(validPid))].sort((a, b) => a - b).slice(0, 256);
  const remove = pid => fs.rm(path.join(registryDir(), `RunnerEditor-${pid}.json`), { force: true });
  const found = await Promise.all(pids.map(async pid => {
    let entry;
    try { entry = await registryEntry(pid); } catch { return null; }
    const alive = await processAlive(entry);
    if (alive === false) { await remove(pid); return null; }
    if (alive === null) {
      if (!await listening(entry.port)) { await remove(pid); return null; }
      // The port may belong to an exited process whose socket wineserver still holds: only a
      // bridge that answers a snapshot request (stale or not) is listed. The entry is kept, so a
      // briefly stalled game is listed again once it answers.
      if (entry.unixPid !== undefined && !await answers(pid)) return null;
    }
    return { pid, endpoint: `tcp://127.0.0.1:${entry.port}` };
  }));
  return found.filter(Boolean);
}
async function discover() {
  if (process.platform !== 'win32') return discoverRegistry();
  const fs = require('node:fs/promises');
  let timer;
  try {
    const names = await Promise.race([
      fs.readdir('\\\\.\\pipe\\'),
      new Promise((_, reject) => { timer = setTimeout(() => reject(new Error('Runtime discovery timed out')), TIMEOUT_MS); }),
    ]);
    return [...new Set(names.filter(name => /^RunnerEditor-[1-9][0-9]{0,9}$/.test(name))
      .map(name => Number(name.slice('RunnerEditor-'.length))).filter(validPid))]
      .sort((a, b) => a - b).slice(0, 256).map(pid => ({ pid, pipe: pipeFor(pid) }));
  } finally { clearTimeout(timer); }
}
module.exports = { discover, snapshot, inspect, registryDir, session, writeScalar, writeStatus, writeLine };
