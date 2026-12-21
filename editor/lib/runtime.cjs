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
  if (!value.capabilities || value.capabilities.inspect !== true || typeof value.capabilities.liveCode !== 'boolean' || value.capabilities.liveAssets !== false) {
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
  mutate: pid => `\\\\.\\pipe\\RunnerMutate-${pid}`, live: pid => `\\\\.\\pipe\\RunnerLive-${pid}` };
// Linux/macOS: the game runs under Wine/Proton, whose named pipes are invisible to native
// processes. RunnerEditor.dll then also listens on 127.0.0.1 and publishes
// RunnerEditor-<pid>-<scope>.json {protocol, pid, scope, port, token} in this directory (see runtime/README.md).
function registryDir() {
  const os = require('node:os');
  const path = require('node:path');
  if (process.env.RUNNER_STUDIO_RUNTIME_DIR) return process.env.RUNNER_STUDIO_RUNTIME_DIR;
  // Same order as TcpRelay.cpp. Not XDG_RUNTIME_DIR: Proton's container has a private one.
  if (process.env.XDG_CACHE_HOME) return path.join(process.env.XDG_CACHE_HOME, 'runner-studio');
  return path.join(os.homedir(), '.cache', 'runner-studio');
}
// RunnerEditor-<wine pid>-<prefix scope>.json. A Wine PID is unique only inside its prefix, so
// the relay adds a 128-bit hash of the prefix (TcpRelay.cpp PrefixIdentity). Older relays wrote
// RunnerEditor-<wine pid>.json without a scope; those legacy entries are still read (scope null).
const REGISTRY_NAME = /^RunnerEditor-([1-9][0-9]{0,9})(?:-([0-9a-f]{32}))?\.json$/;
const validScope = value => typeof value === 'string' && /^[0-9a-f]{32}$/.test(value);
const registryName = (pid, scope) => scope ? `RunnerEditor-${pid}-${scope}.json` : `RunnerEditor-${pid}.json`;
// A runtime reference is a discovered entry {pid, scope} (scope null = legacy entry) or a bare
// PID (scope undefined), which resolves only while exactly one registry entry uses that PID.
function runtimeRef(value) {
  if (validPid(value)) return { pid: value, scope: undefined };
  // Windows discovery entries carry no scope (pipe names are system-wide): same as a bare PID.
  if (!value || typeof value !== 'object' || Array.isArray(value) || !validPid(value.pid) ||
      !(value.scope === undefined || value.scope === null || validScope(value.scope)))
    throw new TypeError('PID must be an integer between 1 and 4294967295 or a discovered runtime entry');
  return { pid: value.pid, scope: value.scope };
}
const notRegistered = pid => Object.assign(new Error(`No runtime registered for PID ${pid}`), { code: 'ENOENT' });
async function registryEntry(runtime) {
  const fs = require('node:fs/promises');
  const path = require('node:path');
  const ref = runtimeRef(runtime);
  let scope = ref.scope;
  if (scope === undefined) {
    let names;
    try { names = await fs.readdir(registryDir()); }
    catch (error) { if (error.code === 'ENOENT') throw notRegistered(ref.pid); throw error; }
    const matches = names.map(name => REGISTRY_NAME.exec(name)).filter(match => match && Number(match[1]) === ref.pid);
    if (matches.length > 1) throw new Error(`Multiple runtimes use Wine PID ${ref.pid} (separate Wine prefixes); choose one from discovery`);
    if (!matches.length) throw notRegistered(ref.pid);
    scope = matches[0][2] ?? null;
  }
  const file = path.join(registryDir(), registryName(ref.pid, scope));
  let value;
  try {
    const handle = await fs.open(file, 'r');
    try {
      const stat = await handle.stat();
      if (!stat.isFile() || stat.size > 512) throw new Error('Runtime registry entry is invalid');
      value = JSON.parse(await handle.readFile('utf8'));
    } finally { await handle.close(); }
  } catch (error) {
    if (error.code === 'ENOENT') throw notRegistered(ref.pid);
    throw error;
  }
  // The scope inside the file must agree with its name; a legacy file carries none.
  if (!value || typeof value !== 'object' || Array.isArray(value) || value.protocol !== 1 || value.pid !== ref.pid ||
      (scope ? value.scope !== scope : value.scope !== undefined) ||
      !Number.isInteger(value.port) || value.port < 1 || value.port > 65535 ||
      typeof value.token !== 'string' || !/^[0-9a-f]{64}$/.test(value.token) ||
      (value.unixPid !== undefined && (!Number.isInteger(value.unixPid) || value.unixPid < 1)) ||
      (value.unixStart !== undefined && (typeof value.unixStart !== 'string' || !/^[0-9]{1,20}$/.test(value.unixStart))))
    throw new Error('Runtime registry entry is invalid');
  return { file, pid: value.pid, scope, port: value.port, token: value.token, unixPid: value.unixPid, unixStart: value.unixStart };
}
// Deletes a stale entry only while the file still holds the token that was judged stale, so a
// relay that has just (re)published the same name keeps its entry (same rule as TcpRelay::Stop).
async function removeStale(entry) {
  const fs = require('node:fs/promises');
  let current;
  try { current = JSON.parse(await fs.readFile(entry.file, 'utf8')); } catch { return; }
  if (current && current.token === entry.token) await fs.rm(entry.file, { force: true });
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
// A successful TCP handshake is insufficient under Wine: wineserver retains an exited
// process's listener. The relay itself must acknowledge this authenticated, pipe-free ping.
// Resolves 'pong' (a live relay), 'dead' (refused, closed or a wrong reply: the entry is stale)
// or 'silent' (accepted but no reply in time). Silent is either a busy machine or a listener
// that wineserver keeps for an exited process; it is not listed, but it is not deleted either,
// so a live game that was merely slow is listed again by the next discovery.
const RELAY_PING_MS = 1000;
function relayPing(entry) {
  return new Promise(resolve => {
    const socket = net.createConnection({ host: '127.0.0.1', port: entry.port });
    let data = Buffer.alloc(0), settled = false;
    const finish = result => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      socket.destroy();
      resolve(result);
    };
    const timer = setTimeout(() => finish('silent'), RELAY_PING_MS);
    socket.once('connect', () => socket.write(`RUNNER-RELAY/1 ${entry.token} ping\n`));
    socket.on('error', () => finish('dead'));
    socket.on('end', () => finish('dead'));
    socket.on('close', () => finish('dead'));
    socket.on('data', chunk => {
      if (data.length + chunk.length > 32) return finish('dead');
      data = Buffer.concat([data, chunk]);
      const newline = data.indexOf(10);
      if (newline < 0) return;
      finish(data.subarray(0, newline).toString('utf8') === 'RUNNER-RELAY/1 pong' ? 'pong' : 'dead');
    });
  });
}
async function snapshot(runtime) {
  const ref = runtimeRef(runtime);
  return readFrame(ref, 'snapshot', MAX_MESSAGE_BYTES, value => validate(value, ref.pid));
}
async function inspect(runtime, query) {
  const ref = runtimeRef(runtime);
  if (!query || Array.isArray(query) || typeof query !== 'object' ||
      !['globals', 'instances', 'instance'].includes(query.kind)) throw new TypeError('Invalid inspector query kind');
  const allowed = query.kind === 'instance' ? ['kind', 'offset', 'instanceId'] : ['kind', 'offset'];
  if (Object.keys(query).some(key => !allowed.includes(key))) throw new TypeError('Unknown inspector query field');
  const offset = query.offset === undefined ? 0 : query.offset;
  if (!Number.isInteger(offset) || offset < 0 || offset > 1000000) throw new TypeError('Invalid inspector offset');
  if (query.kind === 'instance' && (!Number.isInteger(query.instanceId) || query.instanceId < 0 || query.instanceId > 2147483647))
    throw new TypeError('Invalid inspector instance ID');
  const command = query.kind === 'instance' ? `instance ${query.instanceId}` : query.kind;
  return readFrame(ref, 'inspect', 65536,
    value => validateInspector(value, ref.pid, query.kind, query.instanceId ?? null, offset), `${command} ${offset}\n`);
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
async function readFrame(runtime, channel, maxBytes, validateFrame, request, timeoutMs = TIMEOUT_MS) {
  const ref = runtimeRef(runtime);
  const pid = ref.pid;
  const started = performance.now();
  let target, preamble = '';
  if (process.platform === 'win32') target = CHANNEL_PIPES[channel](pid);
  else {
    const entry = await registryEntry(ref);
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
      Math.max(0, timeoutMs - (performance.now() - started)));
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
async function session(runtime) {
  const ref = runtimeRef(runtime);
  return readFrame(ref, 'mutate', MUTATE_MAX_BYTES, value => validateSession(value, ref.pid), 'session\n');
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
async function writeStatus(runtime, nonce, requestId) {
  const ref = runtimeRef(runtime);
  if (typeof nonce !== 'string' || !NONCE.test(nonce) || typeof requestId !== 'string' || !REQUEST_ID.test(requestId))
    throw new TypeError('Invalid write status query');
  return readFrame(ref, 'mutate', MUTATE_MAX_BYTES, value => validateWriteReply(value, ref.pid, requestId, ['status']), `status ${nonce} ${requestId}\n`);
}
// Resolves to the runner's verdict. Invalid input throws TypeError before anything is sent.
// Transport failures and "unknown" replies never resend the write: they ask for its status.
async function writeScalar(runtime, nonce, field, requestId = require('node:crypto').randomUUID()) {
  const ref = runtimeRef(runtime);
  const pid = ref.pid;
  const line = writeLine(nonce, requestId, field);
  let first, failure;
  try { first = await readFrame(ref, 'mutate', MUTATE_MAX_BYTES, value => validateWriteReply(value, pid, requestId, ['write']), line); }
  catch (error) { failure = error; }
  if (first && first.outcome !== 'unknown') return first;
  try {
    const status = await readFrame(ref, 'mutate', MUTATE_MAX_BYTES, value => validateWriteReply(value, pid, requestId, ['status']), `status ${nonce} ${requestId}\n`);
    if (status.outcome === 'unknown' && status.code === 'notFound')
      return { ...status, op: 'write', outcome: 'rejected', code: 'notDelivered', error: 'The write never reached the game thread; nothing was written.' };
    if (status.outcome !== 'unknown') return { ...status, op: 'write', reconciled: true };
  } catch { /* the outcome stays unknown */ }
  const reason = failure ? failure.message : first.error;
  return { protocol: 3, pid, op: 'write', request: requestId, outcome: 'unknown', code: 'transport', duplicate: false,
    before: null, after: null, matches: false, backend: null, room: null,
    error: `No confirmed result (${reason}). The write may or may not have happened; refresh to see the current value.` };
}
async function discoverRegistry() {
  const fs = require('node:fs/promises');
  let names;
  try { names = await fs.readdir(registryDir()); }
  catch (error) { if (error.code === 'ENOENT') return []; throw error; }
  const entries = names.map(name => {
    const match = REGISTRY_NAME.exec(name);
    return match ? { pid: Number(match[1]), scope: match[2] ?? null } : null;
  }).filter(entry => entry && validPid(entry.pid)).slice(0, 256);
  const found = await Promise.all(entries.map(async ref => {
    let entry;
    try { entry = await registryEntry(ref); } catch { return null; } // malformed: never listed, left alone
    const alive = await processAlive(entry);
    const ping = alive === false ? 'dead' : await relayPing(entry);
    if (ping === 'dead') { await removeStale(entry); return null; }
    if (ping === 'silent') return null;
    return { pid: entry.pid, scope: entry.scope, endpoint: `tcp://127.0.0.1:${entry.port}` };
  }));
  return found.filter(Boolean).sort((a, b) => a.pid - b.pid || (a.scope ?? '').localeCompare(b.scope ?? ''));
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
function liveField(text) { return mutateField(text); }
// Mirrors editor/runtime/source/LiveCode.hpp: a 64 KiB body, percent-encoded, in one request line;
// compiler errors are cut to 3000 bytes by the runner. An apply compiles on the game thread, so it
// gets the runner's job time (LiveJobMilliseconds) plus transport slack instead of TIMEOUT_MS.
const LIVE_SOURCE_MAX = 65536, LIVE_MAX_REQUEST = 3 * LIVE_SOURCE_MAX + 512, LIVE_ERROR_MAX = 3100, LIVE_TIMEOUT_MS = 8000;
function validateLiveReply(value, pid, request, ops) {
  if (!value || typeof value !== 'object' || Array.isArray(value) || value.protocol !== 4 || value.pid !== pid || !ops.includes(value.op) ||
      value.request !== request || typeof value.liveCode !== 'boolean' || !['vm','yyc','unknown'].includes(value.runnerType) ||
      !Number.isInteger(value.id) || value.id < 0 || typeof value.duplicate !== 'boolean' ||
      !['applied','rejected','unknown'].includes(value.outcome) || !(value.code === null || boundedText(value.code, 32)) ||
      !(value.error === null || boundedText(value.error, LIVE_ERROR_MAX))) throw new Error('Invalid live-code reply protocol/schema');
  return value;
}
async function liveCommand(runtime, nonce, request, op, target, source, id) {
  const ref=runtimeRef(runtime);
  if (!NONCE.test(nonce) || !REQUEST_ID.test(request)) throw new TypeError('Invalid live-code session or request ID');
  let line;
  if (op === 'apply') {
    if (!boundedText(target,256) || !target || !boundedText(source,LIVE_SOURCE_MAX)) throw new TypeError('Invalid live-code target or source');
    line=`apply ${nonce} ${request} ${liveField(target)} ${liveField(source)}\n`;
  } else if (op === 'revert') {
    if (!Number.isInteger(id)||id<1) throw new TypeError('Invalid live replacement ID'); line=`revert ${nonce} ${request} ${id}\n`;
  } else if (op === 'release' || op === 'heartbeat' || op === 'status') line=`${op} ${nonce} ${request}\n`;
  else throw new TypeError('Invalid live-code operation');
  // Bound the encoded form, not merely the source text.
  if(Buffer.byteLength(line)>LIVE_MAX_REQUEST) throw new TypeError('Live-code request is too large');
  return readFrame(ref,'live',MUTATE_MAX_BYTES,value=>validateLiveReply(value,ref.pid,request,[op]),line,op==='apply'||op==='revert'||op==='release'?LIVE_TIMEOUT_MS:TIMEOUT_MS);
}
async function liveStatus(runtime, nonce, request) {
  return liveCommand(runtime, nonce, request, 'status');
}
async function confirmedLiveCommand(runtime, nonce, request, op, target, source, id) {
  // Input validation is local and must not be converted into an uncertain runner outcome.
  if(op === 'apply' && (!boundedText(target,256) || !target || !boundedText(source,LIVE_SOURCE_MAX))) throw new TypeError('Invalid live-code target or source');
  if(op === 'revert' && (!Number.isInteger(id) || id < 1)) throw new TypeError('Invalid live replacement ID');
  let first, failure;
  try { first=await liveCommand(runtime,nonce,request,op,target,source,id); }
  catch(error) { failure=error; }
  if(first && first.outcome !== 'unknown') return first;
  try {
    const status=await liveStatus(runtime,nonce,request);
    if(status.outcome !== 'unknown') return {...status,op,reconciled:true};
    if(status.code === 'notFound') return {...status,op,outcome:'rejected',code:'notDelivered',error:'The request never reached the game thread; no live change was made.'};
  } catch { /* outcome remains unknown */ }
  const reason=failure?.message || first?.error || 'transport failure';
  return {protocol:4,pid:runtimeRef(runtime).pid,op,request,outcome:'unknown',code:'transport',duplicate:false,id:0,liveCode:false,runnerType:'unknown',
    error:`No confirmed result (${reason}). The replacement may or may not have happened; disconnect or restart the runner to restore original code.`};
}
// Live decompilation (ROADMAP 68): the GML the VM runs now for one named script/code entry,
// generated by the game's decompiler. Read-only: no status reconciliation, nothing to undo.
// Mirrors LiveCode.hpp: up to 256 KiB of GML, JSON-escaped at most 2x.
const LIVE_DECOMPILE_MAX = 4 * LIVE_SOURCE_MAX, LIVE_DECOMPILE_FRAME_MAX = 2 * LIVE_DECOMPILE_MAX + 4096;
const CODE_NAME = /^[A-Za-z0-9_@]{1,200}$/;
const DATA_DIR = /^(?:\.|[A-Za-z0-9_-][A-Za-z0-9_ .-]{0,63}(?:\/[A-Za-z0-9_-][A-Za-z0-9_ .-]{0,63}){0,3})$/;
function validateDecompileReply(value, pid, request) {
  validateLiveReply(value, pid, request, ['decompile']);
  const ok = value.outcome === 'applied';
  if (value.generated !== true || typeof value.body !== 'boolean' || typeof value.owned !== 'boolean' ||
      !Number.isInteger(value.bytes) || value.bytes < 0 ||
      !(ok ? typeof value.source === 'string' && Buffer.byteLength(value.source) <= LIVE_DECOMPILE_MAX : value.source === null) ||
      !(ok ? typeof value.digest === 'string' && /^[0-9a-f]{16}$/.test(value.digest) : value.digest === null) ||
      !(value.entry === null || (typeof value.entry === 'string' && CODE_NAME.test(value.entry))) ||
      // dataDir: the data.win folder relative to the game folder; absent from older bridges.
      !(value.dataDir === undefined || value.dataDir === null || (typeof value.dataDir === 'string' && DATA_DIR.test(value.dataDir))) ||
      (value.owned && value.id < 1)) throw new Error('Invalid live decompile reply protocol/schema');
  return value;
}
async function liveDecompile(runtime, nonce, request, target) {
  const ref = runtimeRef(runtime);
  if (!NONCE.test(nonce) || !REQUEST_ID.test(request)) throw new TypeError('Invalid live-code session or request ID');
  if (typeof target !== 'string' || !CODE_NAME.test(target)) throw new TypeError('Invalid decompile target');
  return readFrame(ref, 'live', LIVE_DECOMPILE_FRAME_MAX, value => validateDecompileReply(value, ref.pid, request),
    `decompile ${nonce} ${request} ${liveField(target)}\n`, LIVE_TIMEOUT_MS);
}
async function liveSession(runtime) {
  const ref = runtimeRef(runtime);
  return readFrame(ref, 'live', MUTATE_MAX_BYTES, value => {
    if (!value || typeof value !== 'object' || Array.isArray(value) || value.protocol !== 4 || value.pid !== ref.pid || value.op !== 'session' ||
        !(value.nonce === null || NONCE.test(value.nonce)) || typeof value.liveCode !== 'boolean' ||
        !['vm', 'yyc', 'unknown'].includes(value.runnerType) || !(value.error === null || boundedText(value.error, LIVE_ERROR_MAX))) throw new Error('Invalid live-code session protocol/schema');
    return value;
  }, 'session\n');
}
module.exports = { discover, snapshot, inspect, registryDir, registryEntry, session, writeScalar, writeStatus, writeLine, liveSession, LIVE_SOURCE_MAX,
  liveDecompile, LIVE_DECOMPILE_MAX, DATA_DIR,
  liveApply: (runtime, nonce, request, target, source) => confirmedLiveCommand(runtime, nonce, request, 'apply', target, source),
  liveRevert: (runtime, nonce, request, id) => confirmedLiveCommand(runtime, nonce, request, 'revert', '', '', id),
  liveRelease: (runtime, nonce, request) => confirmedLiveCommand(runtime, nonce, request, 'release'),
  liveHeartbeat: (runtime, nonce, request) => liveCommand(runtime, nonce, request, 'heartbeat') };
