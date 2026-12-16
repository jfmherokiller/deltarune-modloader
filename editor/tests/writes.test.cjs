'use strict';
// SYNTHETIC mutate-channel fixtures (ROADMAP 13); these tests never open a game. They prove the
// client grammar, validation and unknown-outcome reconciliation, not live application.
const { test } = require('node:test');
const assert = require('node:assert/strict');
const { serve } = require('./transport-fixture.cjs');
const runtime = require('../lib/runtime.cjs');
const scalar = require('../ui/scalar-format.js');
const NONCE = '0123456789abcdef0123456789abcdef';
const fixture = (handler, body) => serve('mutate', process.pid, handler, body);
const field = (overrides = {}) => ({ room: 'SYNTHETIC_room', target: 'global', object: '', source: 'dynamic', name: 'gold',
  type: 'real', expected: '10', value: '99.5', ...overrides });
const reply = (request, overrides = {}) => ({ protocol: 3, pid: process.pid, op: 'write', request, outcome: 'applied', code: null,
  duplicate: false, before: { type: 'real', value: '10' }, after: { type: 'real', value: '99.5' }, matches: true,
  backend: 'vm/gml-variable', runnerType: 'vm', room: 'SYNTHETIC_room', sampledAt: Date.now(), error: null, ...overrides });
const lines = socket => new Promise(resolve => { let text = ''; socket.on('data', chunk => { text += chunk; if (text.includes('\n')) resolve(text); }); });
const idOf = line => line.split(' ')[2];

test('scalar validation mirrors the runner rules (SYNTHETIC)', () => {
  for (const [type, ok, bad] of [
    ['real', ['0', '-12.5e2', '.5', '1.'], ['', 'nan', 'Infinity', '1e999', '0x10', '+1', '1 ', '1,5']],
    ['int32', ['-2147483648', '2147483647', '0'], ['2147483648', '1.0', 'abc', '']],
    ['int64', ['9223372036854775807', '-9223372036854775808'], ['9223372036854775808', '1e3']],
    ['bool', ['true', 'false'], ['1', 'True', '']],
    ['string', ['', 'café', 'x'.repeat(511)], ['x'.repeat(512), 'a\0b', '\ud800']]]) {
    for (const value of ok) assert.equal(scalar.validate(type, value), null, `${type} ${value}`);
    for (const value of bad) assert.notEqual(scalar.validate(type, value), null, `${type} ${JSON.stringify(value)}`);
  }
  for (const type of ['array', 'object', 'pointer', 'reference', 'undefined', 'null', 'unset']) {
    assert.equal(scalar.writableType(type), false); assert.notEqual(scalar.validate(type, '1'), null);
  }
});

test('write lines encode every free-text field and refuse invalid requests before connecting', async () => {
  const line = runtime.writeLine(NONCE, 'r-1', field({ target: 100001, object: 'obj player', name: 'a b', type: 'string', expected: '', value: 'café "x"\n' }));
  assert.equal(line, `write ${NONCE} r-1 =SYNTHETIC_room 100001 =obj%20player dynamic =a%20b string = =caf%C3%A9%20%22x%22%0A\n`);
  let connections = 0;
  await fixture(socket => { connections++; socket.end(); }, async () => {
    for (const bad of [field({ type: 'array' }), field({ value: 'lots' }), field({ target: 'global', object: 'x' }), field({ target: -1 }),
      field({ target: 100001, object: '' }), field({ source: 'builtin' }), field({ name: '' }), field({ extra: 1 }), field({ room: 'x'.repeat(513) })])
      await assert.rejects(runtime.writeScalar(process.pid, NONCE, bad), TypeError);
    await assert.rejects(runtime.writeScalar(process.pid, 'not-a-nonce', field()), TypeError);
    await assert.rejects(runtime.writeScalar(0, NONCE, field()), /PID/);
  });
  assert.equal(connections, 0);
});

test('session and applied write round-trip with readback (SYNTHETIC)', async () => {
  const seen = [];
  await fixture(async socket => {
    const line = await lines(socket); seen.push(line);
    if (line === 'session\n') socket.end(JSON.stringify({ protocol: 3, pid: process.pid, op: 'session', nonce: NONCE, runnerType: 'yyc',
      writeScalars: true, writeBuiltins: true, sampledAt: Date.now(), error: null }) + '\n');
    else socket.end(JSON.stringify(reply(idOf(line))) + '\n');
  }, async () => {
    const granted = await runtime.session(process.pid);
    assert.equal(granted.nonce, NONCE); assert.equal(granted.runnerType, 'yyc');
    const result = await runtime.writeScalar(process.pid, NONCE, field(), 'abc-1');
    assert.equal(result.outcome, 'applied'); assert.equal(result.after.value, '99.5'); assert.equal(result.matches, true);
  });
  assert.deepEqual(seen, ['session\n', `write ${NONCE} abc-1 =SYNTHETIC_room global = dynamic =gold real =10 =99.5\n`]);
});

test('a lost reply is reconciled by status and the write is never resent (SYNTHETIC)', async () => {
  const seen = [];
  await fixture(async socket => {
    const line = await lines(socket); seen.push(line);
    if (line.startsWith('write ')) socket.destroy(); // reply lost after dispatch
    else socket.end(JSON.stringify(reply(line.trim().split(' ')[2], { op: 'status' })) + '\n');
  }, async () => {
    const result = await runtime.writeScalar(process.pid, NONCE, field(), 'lost-1');
    assert.equal(result.outcome, 'applied'); assert.equal(result.reconciled, true);
  });
  assert.equal(seen.filter(line => line.startsWith('write ')).length, 1);
  assert.equal(seen[1], `status ${NONCE} lost-1\n`);
});

test('"unknown" replies and undelivered writes report honest outcomes (SYNTHETIC)', async () => {
  let mode = 'unknown';
  await fixture(async socket => {
    const line = await lines(socket), id = line.trim().split(' ')[2];
    if (line.startsWith('write ')) socket.end(JSON.stringify(reply(id, { outcome: 'unknown', code: 'timeout', before: null, after: null, matches: false, error: 'took too long' })) + '\n');
    else if (mode === 'notFound') socket.end(JSON.stringify(reply(id, { op: 'status', outcome: 'unknown', code: 'notFound', before: null, after: null, matches: false, error: 'no record' })) + '\n');
    else socket.destroy();
  }, async () => {
    let result = await runtime.writeScalar(process.pid, NONCE, field(), 'u-1');
    assert.equal(result.outcome, 'unknown'); assert.match(result.error, /may or may not/);
    mode = 'notFound';
    result = await runtime.writeScalar(process.pid, NONCE, field(), 'u-2');
    assert.equal(result.outcome, 'rejected'); assert.equal(result.code, 'notDelivered');
  });
});

test('malformed or mismatched write replies are rejected (SYNTHETIC)', async () => {
  for (const bad of [{ protocol: 2 }, { request: 'other' }, { outcome: 'maybe' }, { before: { type: 1, value: '1' } }, { pid: 1 }]) {
    await fixture(async socket => {
      const line = await lines(socket), id = line.trim().split(' ')[2];
      socket.end(JSON.stringify({ ...reply(id), ...bad }) + '\n');
    }, async () => {
      const result = await runtime.writeScalar(process.pid, NONCE, field(), 'm-1');
      assert.equal(result.outcome, 'unknown'); // never treated as applied
    });
  }
});

test('inspector pages may mark scalar rows writable, never containers', async () => {
  const row = overrides => ({ name: 'v', type: 'real', value: '1', source: 'dynamic', readOnly: false, ...overrides });
  const page = items => ({ protocol: 2, pid: process.pid, kind: 'globals', target: null, offset: 0, items, hasMore: false,
    sampledAt: Date.now(), ageMs: 0, room: 'SYNTHETIC_room', error: null });
  await serve('inspect', process.pid, socket => socket.once('data', () => socket.end(JSON.stringify(page([row(), row({ name: 'w', type: 'array', readOnly: true, reason: 'Type is not a Tier B scalar' })])) + '\n')), async () => {
    const result = await runtime.inspect(process.pid, { kind: 'globals' });
    assert.equal(result.items[0].readOnly, false); assert.equal(result.items[1].reason, 'Type is not a Tier B scalar');
  });
  for (const bad of [row({ type: 'array' }), row({ readOnly: 'no' }), row({ reason: 'x' })]) {
    await serve('inspect', process.pid, socket => socket.once('data', () => socket.end(JSON.stringify(page([bad])) + '\n')), async () => {
      await assert.rejects(runtime.inspect(process.pid, { kind: 'globals' }), /Invalid or duplicate inspector row/);
    });
  }
});
