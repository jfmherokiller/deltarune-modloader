'use strict';
// SYNTHETIC TEST FIXTURES ONLY: no game is started, contacted, or modified.
const { test } = require('node:test');
const assert = require('node:assert/strict');
const { serve, WINDOWS, PIPES } = require('./transport-fixture.cjs');
const path = require('node:path');
const fs = require('node:fs');
const runtimePath = path.join(__dirname, '../lib/runtime.cjs');
const sample = (overrides = {}) => ({ protocol: 1, pid: process.pid, room: 'SYNTHETIC_TEST_ROOM',
  events: 123, sampledAt: Date.now(), ageMs: 0, runnerType: 'unknown',
  capabilities: { inspect: true, liveCode: false, liveAssets: false },
  testFixture: 'synthetic-not-game-telemetry', ...overrides });
const fixture = (handler, body) => serve('snapshot', process.pid, handler, body);
test('runtime transport exists and reads newline JSON from a real local pipe (SYNTHETIC)', async () => {
  assert.ok(fs.existsSync(runtimePath), 'runtime client implementation is missing');
  const runtime = require(runtimePath);
  let receivedBytes = 0;
  await fixture(socket => { socket.on('data', chunk => { receivedBytes += chunk.length; }); socket.write(JSON.stringify(sample()) + '\n'); }, async () => {
    const value = await runtime.snapshot(process.pid);
    assert.equal(value.room, 'SYNTHETIC_TEST_ROOM');
    assert.deepEqual(value.capabilities, { inspect: true, liveCode: false, liveAssets: false });
    assert.equal(receivedBytes, 0, 'client must never send a command');
  });
});
test('rejects invalid schema, PID mismatch, stale or malformed telemetry (SYNTHETIC)', async t => {
  const runtime = require(runtimePath);
  const invalid = [
    ['wrong protocol', sample({ protocol: 2 })],
    ['wrong pid', sample({ pid: process.pid + 1 })],
    ['invalid capability type', sample({ capabilities: { inspect: true, liveCode: 'true', liveAssets: false } })],
    ['wrong room', sample({ room: {} })],
    ['invalid events', sample({ events: -1 })],
    ['unknown runner type', sample({ runnerType: 'interpreter' })],
    ['stale monotonic age', sample({ ageMs: 5000 })],
    ['missing age', sample({ ageMs: undefined })],
    ['stale wall timestamp', sample({ sampledAt: Date.now() - 60000 })],
    ['future timestamp', sample({ sampledAt: Date.now() + 60000 })],
    ['null document', null],
    ['array document', []],
  ];
  for (const [name, value] of invalid) await t.test(name, async () => {
    await fixture(socket => socket.end(JSON.stringify(value) + '\n'), async () => {
      await assert.rejects(runtime.snapshot(process.pid), /protocol|snapshot|stale|timestamp|capabilit|age/i);
    });
  });
  await t.test('malformed JSON', async () => {
    await fixture(socket => socket.end('{bad}\n'), async () => { await assert.rejects(runtime.snapshot(process.pid)); });
  });
});
test('bounds incomplete, stalled, oversized and invalid UTF-8 frames (SYNTHETIC)', async t => {
  const runtime = require(runtimePath);
  const cases = [
    ['stalled', () => {}],
    ['truncated', socket => socket.end('{"protocol":1}')],
    ['oversized', socket => socket.write('x'.repeat(5000))],
    ['invalid UTF-8', socket => socket.end(Buffer.from(JSON.stringify(sample()).replace('SYNTHETIC_TEST_ROOM', '\xff') + '\n', 'latin1'))],
  ];
  for (const [name, handler] of cases) await t.test(name, async () => {
    await fixture(handler, async () => {
      const result = await Promise.race([
        runtime.snapshot(process.pid).then(() => 'resolved', () => 'rejected'),
        new Promise(resolve => { const timer = setTimeout(() => resolve('hung'), 2200); timer.unref(); }),
      ]);
      assert.equal(result, 'rejected');
    });
  });
});
test('live-code session uses its own authenticated command channel (SYNTHETIC)', async () => {
  const runtime = require(runtimePath);
  let command = '';
  await serve('live', process.pid, socket => {
    socket.on('data', bytes => {
      command += bytes.toString('utf8');
      socket.end(JSON.stringify({protocol:4,pid:process.pid,op:'session',nonce:'a'.repeat(32),liveCode:true,runnerType:'vm',error:null}) + '\n');
    });
  }, async () => {
    const session = await runtime.liveSession(process.pid);
    assert.equal(session.liveCode, true);
    assert.equal(session.runnerType, 'vm');
    assert.equal(command, 'session\n');
  });
});
test('live-code heartbeat stays inside the fixed runner request frame (SYNTHETIC)', async () => {
  const runtime = require(runtimePath); let command = '';
  await serve('live', process.pid, socket => socket.on('data', bytes => {
    command += bytes.toString('utf8');
    socket.end(JSON.stringify({protocol:4,pid:process.pid,op:'heartbeat',request:'lease-1',id:0,liveCode:true,runnerType:'vm',outcome:'applied',duplicate:false,code:null,error:null}) + '\n');
  }), async () => {
    const response = await runtime.liveHeartbeat(process.pid, 'a'.repeat(32), 'lease-1');
    assert.equal(response.outcome, 'applied');
    assert.equal(command, `heartbeat ${'a'.repeat(32)} lease-1\n`);
    // 64 KiB of source is the runner's limit (LiveSourceMax), counted in UTF-8 bytes
    await assert.rejects(runtime.liveApply(process.pid,'a'.repeat(32),'large','t','✓'.repeat(runtime.LIVE_SOURCE_MAX / 3 + 1)), /invalid/i);
  });
});
test('live-code apply sends a 64 KiB body in one line and waits for a slow in-game compile (SYNTHETIC)', async () => {
  const runtime = require(runtimePath); let command = '';
  const source = 'x = "{}";\n'.repeat(Math.floor(runtime.LIVE_SOURCE_MAX / 10));
  const error = 'compile failed: ' + 'Unexpected token around line 9, column 2. '.repeat(70); // ~3000 bytes, like the runner's cut
  await serve('live', process.pid, socket => socket.on('data', bytes => {
    command += bytes.toString('utf8'); if (!command.endsWith('\n')) return;
    // 2.5 s: longer than the 1.2 s inspect timeout, within the runner's job time
    setTimeout(() => socket.end(JSON.stringify({protocol:4,pid:process.pid,op:'apply',request:'big-1',id:0,liveCode:true,runnerType:'yyc',outcome:'rejected',duplicate:false,code:'apply',sampledAt:Date.now(),error:error.slice(0,3000)}) + '\n'), 2500);
  }), async () => {
    const reply = await runtime.liveApply(process.pid, 'a'.repeat(32), 'big-1', 'gml_Script_scr_x', source);
    assert.equal(reply.outcome, 'rejected');
    assert.match(reply.error, /around line 9/);
    const [op, nonce, request, target, body] = command.trimEnd().split(' ');
    assert.deepEqual([op, nonce, request, target], ['apply', 'a'.repeat(32), 'big-1', '=gml_Script_scr_x']);
    assert.equal(decodeURIComponent(body.slice(1)), source);
  });
});
test('live-code apply reconciles a lost reply by request status and never re-applies (SYNTHETIC)', async () => {
  const runtime = require(runtimePath); const commands = [];
  await serve('live', process.pid, socket => { let line = ''; socket.on('data', bytes => {
    line += bytes.toString('utf8'); if (!line.endsWith('\n')) return;
    commands.push(line);
    if (line.startsWith('apply ')) return socket.destroy(); // the reply is lost after the game applied it
    socket.end(JSON.stringify({protocol:4,pid:process.pid,op:'status',request:'lost-1',id:9,liveCode:true,runnerType:'vm',outcome:'applied',duplicate:true,code:null,sampledAt:Date.now(),error:null}) + '\n');
  }); }, async () => {
    const reply = await runtime.liveApply(process.pid, 'a'.repeat(32), 'lost-1', 'gml_Object_obj_x_Step_0', 'x += 1;');
    assert.equal(reply.outcome, 'applied'); assert.equal(reply.id, 9); assert.equal(reply.reconciled, true);
    assert.equal(commands.filter(c => c.startsWith('apply ')).length, 1);
    assert.equal(commands.at(-1), `status ${'a'.repeat(32)} lost-1\n`);
  });
});
test('live decompile is read-only, validates its reply and accepts large generated text (SYNTHETIC)', async () => {
  const runtime = require(runtimePath); const commands = [];
  const base = {protocol:4,pid:process.pid,op:'decompile',id:0,liveCode:true,runnerType:'vm',outcome:'applied',duplicate:false,code:null,
    generated:true,entry:'gml_Object_obj_x_Step_0',bytes:64,digest:'00112233aabbccdd',body:false,owned:false,sampledAt:Date.now(),error:null};
  const big = '"\\'.repeat(runtime.LIVE_DECOMPILE_MAX / 2);   // every byte escaped: the largest frame
  let reply = null;
  await serve('live', process.pid, socket => { let line = ''; socket.on('data', bytes => {
    line += bytes.toString('utf8'); if (!line.endsWith('\n')) return;
    commands.push(line); const request = line.split(' ')[2];
    socket.end(JSON.stringify({...base, request, ...reply}) + '\n');
  }); }, async () => {
    reply = {source:big};
    const ok = await runtime.liveDecompile(process.pid, 'a'.repeat(32), 'd-1', 'gml_Object_obj_x_Step_0');
    assert.equal(ok.source, big); assert.equal(ok.generated, true);
    assert.equal(commands.at(-1), `decompile ${'a'.repeat(32)} d-1 =gml_Object_obj_x_Step_0\n`);
    // dataDir: the data.win folder ('.' = game folder); bridges before it omit the field.
    for (const dataDir of ['chapter5_windows', '.', null, 'sub dir/x']) {
      reply = {source:'x', dataDir};
      assert.equal((await runtime.liveDecompile(process.pid, 'a'.repeat(32), 'd-5', 'gml_Object_obj_x_Step_0')).dataDir, dataDir);
    }
    reply = {outcome:'rejected',code:'decompile',source:null,digest:null,error:'bytecode at word 3: branch target outside the code'};
    assert.match((await runtime.liveDecompile(process.pid, 'a'.repeat(32), 'd-2', 'gml_Object_obj_x_Step_0')).error, /branch target/);
    for (const bad of [{generated:false,source:'x'}, {source:null}, {source:'x',digest:'nothex'}, {source:'x',owned:true,id:0}, {source:'x',entry:'../x'}, {source:'x',dataDir:'../up'}, {source:'x',dataDir:'C:/abs'}, {source:'x',dataDir:'/abs'}, {source:'x',dataDir:5}, {source:'x'.repeat(runtime.LIVE_DECOMPILE_MAX + 1)}]) {
      reply = bad;
      await assert.rejects(runtime.liveDecompile(process.pid, 'a'.repeat(32), 'd-3', 'gml_Object_obj_x_Step_0'), JSON.stringify(bad).slice(0, 60));
    }
  });
  // Targets are names, never addresses or paths: refused before anything is sent.
  for (const target of ['', 'a b', '../x', 'x'.repeat(201), 'gml_Object_x\n'])
    await assert.rejects(runtime.liveDecompile(process.pid, 'a'.repeat(32), 'd-4', target), /Invalid decompile target/);
});
test('rejects nonnumeric and out-of-range PID before opening any pipe', async () => {
  const runtime = require(runtimePath);
  for (const pid of [0, -1, 1.5, '123', '../remote', NaN, 4294967296]) {
    await assert.rejects(runtime.snapshot(pid), /PID/i);
  }
});
test('discovers exact per-PID pipe names without sending commands (SYNTHETIC)', { skip: !WINDOWS }, async () => {
  const runtime = require(runtimePath);
  assert.equal(typeof runtime.discover, 'function');
  let connects = 0;
  await fixture(() => { connects++; }, async () => {
    const entries = await runtime.discover();
    assert.ok(entries.some(entry => entry.pid === process.pid && entry.pipe === PIPES.snapshot(process.pid)));
    assert.ok(entries.every(entry => Number.isInteger(entry.pid) && entry.pipe === `\\\\.\\pipe\\RunnerEditor-${entry.pid}`));
    assert.equal(connects, 0);
  });
});
test('handles fragmented UTF-8 without game-specific globals (SYNTHETIC)', async () => {
  const runtime = require(runtimePath);
  await fixture(socket => {
    const bytes = Buffer.from(JSON.stringify(sample({ room: 'SYNTHETIC_雪', sampledAt: undefined })) + '\n');
    const split = bytes.indexOf(Buffer.from('雪')) + 1;
    socket.write(bytes.subarray(0, split));
    setTimeout(() => { if (!socket.destroyed) socket.end(bytes.subarray(split)); }, 15);
  }, async () => {
    const value = await runtime.snapshot(process.pid);
    assert.equal(value.room, 'SYNTHETIC_雪');
    assert.equal(value.gold, undefined);
    assert.equal(value.chapter, undefined);
  });
});
const nativeTests = path.join(__dirname, '../runtime/build/native-tests.exe');
// Linux: run the production C++ transport under wine; it then serves through TcpRelay.
const wine = !WINDOWS && process.env.WINE !== '' && require('node:child_process').spawnSync(process.env.WINE || 'wine', ['--version']).status === 0;
test('production native transport interoperates with Node (SYNTHETIC, no game)', { skip: !fs.existsSync(nativeTests) || (!WINDOWS && !wine) }, async () => {
  const { spawn } = require('node:child_process');
  const { once } = require('node:events');
  const runtime = require(runtimePath);
  const child = WINDOWS ? spawn(nativeTests, ['--serve-synthetic'], { stdio: ['pipe', 'pipe', 'pipe'] })
    : spawn(process.env.WINE || 'wine', [nativeTests, '--serve-synthetic'], { stdio: ['pipe', 'pipe', 'pipe'], env: { ...process.env, WINEDEBUG: '-all' } });
  let output = '';
  let pid = child.pid;
  const exited = once(child, 'exit');
  try {
    await new Promise((resolve, reject) => {
      const timer = setTimeout(() => reject(new Error('Synthetic native fixture did not become ready')), WINDOWS ? 3000 : 20000);
      child.once('error', error => { clearTimeout(timer); reject(error); });
      child.once('exit', () => { clearTimeout(timer); reject(new Error('Synthetic fixture exited before ready: ' + output)); });
      child.stdout.on('data', chunk => {
        output += chunk;
        const ready = /SYNTHETIC_READY pid=(\d+) relay=(\d)/.exec(output);
        if (ready) { clearTimeout(timer); pid = Number(ready[1]); resolve(); }
      });
    });
    if (!WINDOWS) assert.match(output, /relay=1/, 'TcpRelay did not start under wine');
    assert.ok((await runtime.discover()).some(entry => entry.pid === pid));
    for (let i = 0; i < 5; i++) {
      const result = await runtime.snapshot(pid);
      assert.match(result.room, /^SYNTHETIC_NATIVE_TEST/);
      assert.equal(result.runnerType, 'unknown');
      assert.equal(result.chapter, undefined);
      await new Promise(resolve => setTimeout(resolve, 25));
    }
  } finally { child.stdin.end('stop\n'); }
  const [code] = await exited;
  assert.equal(code, 0);
});
test('counts transport time against monotonic sample freshness (SYNTHETIC)', async () => {
  const runtime = require(runtimePath);
  await fixture(socket => {
    const frame = JSON.stringify(sample({ ageMs: 2990, sampledAt: undefined })) + '\n';
    setTimeout(() => { if (!socket.destroyed) socket.end(frame); }, 60);
  }, async () => { await assert.rejects(runtime.snapshot(process.pid), /stale/i); });
});
test('Wine relay registry: discovery lists live entries, prunes dead ones, rejects malformed ones (SYNTHETIC)', { skip: WINDOWS }, async () => {
  const runtime = require(runtimePath);
  const { registry } = require('./transport-fixture.cjs');
  const net = require('node:net');
  // A port nobody listens on: bind then close to obtain one.
  const dead = net.createServer();
  await new Promise(resolve => dead.listen({ host: '127.0.0.1', port: 0 }, resolve));
  const deadPort = dead.address().port;
  await new Promise(resolve => dead.close(resolve));
  const stale = path.join(registry, 'RunnerEditor-4000000001-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.json');
  fs.writeFileSync(stale, JSON.stringify({ protocol: 1, pid: 4000000001, scope: 'aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa', port: deadPort, token: 'a'.repeat(64) }));
  const malformed = path.join(registry, 'RunnerEditor-4000000002-bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb.json');
  fs.writeFileSync(malformed, JSON.stringify({ protocol: 1, pid: 4000000002, scope: 'bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb', port: deadPort, token: 'short' }));
  try {
    await fixture(socket => socket.end(JSON.stringify(sample()) + '\n'), async ({ port }) => {
      const entries = await runtime.discover();
      const found = entries.find(entry => entry.pid === process.pid);
      assert.equal(found.endpoint, `tcp://127.0.0.1:${port}`);
      assert.match(found.scope, /^[0-9a-f]{32}$/);
      assert.ok(!entries.some(entry => entry.pid >= 4000000001));
    });
    assert.equal(fs.existsSync(stale), false, 'refused entry should be pruned');
    assert.equal(fs.existsSync(malformed), true, 'malformed entries are skipped, never trusted or deleted');
    await assert.rejects(runtime.snapshot(4000000002), /registry/i);
    await assert.rejects(runtime.snapshot(4000000003), /No runtime registered/);
  } finally { fs.rmSync(malformed, { force: true }); fs.rmSync(stale, { force: true }); }
});
test('Wine relay registry: same Wine PID entries from separate prefixes are independently discoverable (SYNTHETIC)', { skip: WINDOWS }, async () => {
  const runtime = require(runtimePath);
  const pid = 4000000005;
  const alpha = 'aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa';
  const beta = 'bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb';
  await serve('snapshot', pid, socket => socket.end(JSON.stringify(sample({ pid, room: 'PREFIX_ALPHA' })) + '\n'), async () => {
    await serve('snapshot', pid, socket => socket.end(JSON.stringify(sample({ pid, room: 'PREFIX_BETA' })) + '\n'), async () => {
      const entries = (await runtime.discover()).filter(entry => entry.pid === pid);
      assert.deepEqual(entries.map(entry => entry.scope), [alpha, beta]);
      assert.equal((await runtime.snapshot(entries[0])).room, 'PREFIX_ALPHA');
      assert.equal((await runtime.snapshot(entries[1])).room, 'PREFIX_BETA');
      await assert.rejects(runtime.snapshot(pid), /Multiple runtimes use Wine PID/);
    }, beta);
  }, alpha);
});
test('Wine relay registry: legacy unscoped entries stay discoverable; mismatched scopes are rejected (SYNTHETIC)', { skip: WINDOWS }, async () => {
  const runtime = require(runtimePath);
  const { registry } = require('./transport-fixture.cjs');
  const pid = 4000000007;
  const scope = 'eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee';
  const legacy = path.join(registry, `RunnerEditor-${pid}.json`);
  const forged = path.join(registry, `RunnerEditor-${pid}-ffffffffffffffffffffffffffffffff.json`);
  try {
    await serve('snapshot', pid, socket => socket.end(JSON.stringify(sample({ pid, room: 'LEGACY_OR_SCOPED' })) + '\n'), async ({ file }) => {
      const { scope: _scope, ...old } = JSON.parse(fs.readFileSync(file, 'utf8'));
      fs.writeFileSync(legacy, JSON.stringify(old)); // what a relay built before prefix scopes writes
      // Scope in the body disagreeing with the name (or present in a legacy name) is malformed:
      // never listed, and not deleted either (it may belong to some other writer).
      fs.writeFileSync(forged, JSON.stringify({ ...old, scope }));
      const entries = (await runtime.discover()).filter(entry => entry.pid === pid);
      assert.deepEqual(entries.map(entry => entry.scope), [null, scope]);
      assert.equal((await runtime.snapshot({ pid, scope: null })).room, 'LEGACY_OR_SCOPED');
      await assert.rejects(runtime.snapshot(pid), /Multiple runtimes use Wine PID/);
      assert.equal(fs.existsSync(forged), true);
      fs.writeFileSync(legacy, JSON.stringify({ ...old, scope }));
      assert.deepEqual((await runtime.discover()).filter(entry => entry.pid === pid).map(entry => entry.scope), [scope]);
      await assert.rejects(runtime.snapshot({ pid, scope: null }), /invalid/);
      fs.rmSync(legacy); fs.rmSync(forged);
      assert.equal((await runtime.snapshot(pid)).room, 'LEGACY_OR_SCOPED'); // unique again: a bare PID resolves
    }, scope);
  } finally { fs.rmSync(legacy, { force: true }); fs.rmSync(forged, { force: true }); }
});
test('Wine relay registry: a stale entry republished with a new token is not deleted; silent ones are kept (SYNTHETIC)', { skip: WINDOWS }, async () => {
  const runtime = require(runtimePath);
  const { registry } = require('./transport-fixture.cjs');
  const net = require('node:net');
  const pid = 4000000008;
  const scope = '99999999999999999999999999999999';
  const file = path.join(registry, `RunnerEditor-${pid}-${scope}.json`);
  // A listener that hangs up without a pong (after a delay) is stale. While discovery waits,
  // the same name is republished by a new relay (new token): discovery must not delete it.
  const hangup = net.createServer(socket => setTimeout(() => socket.destroy(), 400));
  await new Promise(resolve => hangup.listen({ host: '127.0.0.1', port: 0 }, resolve));
  // A listener that accepts and never answers (busy, or wineserver holding an exited process's
  // socket) is not listed, and not deleted either.
  const silent = net.createServer(() => {});
  await new Promise(resolve => silent.listen({ host: '127.0.0.1', port: 0 }, resolve));
  const silentFile = path.join(registry, `RunnerEditor-${pid}-88888888888888888888888888888888.json`);
  const stale = { protocol: 1, pid, scope, port: hangup.address().port, token: '1'.repeat(64) };
  fs.writeFileSync(file, JSON.stringify(stale));
  fs.writeFileSync(silentFile, JSON.stringify({ ...stale, scope: '88888888888888888888888888888888', port: silent.address().port }));
  try {
    const discovery = runtime.discover();
    await new Promise(resolve => setTimeout(resolve, 150));
    fs.writeFileSync(file, JSON.stringify({ ...stale, token: '2'.repeat(64) }));
    assert.ok(!(await discovery).some(entry => entry.pid === pid));
    assert.equal(JSON.parse(fs.readFileSync(file, 'utf8')).token, '2'.repeat(64), 'the republished entry must survive');
    assert.equal(fs.existsSync(silentFile), true, 'a silent relay entry must not be deleted');
    await runtime.discover(); // still stale (same port), and now holding the judged token: pruned
    assert.equal(fs.existsSync(file), false);
    assert.equal(fs.existsSync(silentFile), true);
  } finally {
    fs.rmSync(file, { force: true });
    fs.rmSync(silentFile, { force: true });
    hangup.close(); silent.close();
  }
});
test('Wine relay registry: entries naming an exited Unix process are pruned even if the port still accepts (SYNTHETIC)', { skip: process.platform !== 'linux' }, async () => {
  const runtime = require(runtimePath);
  const { registry } = require('./transport-fixture.cjs');
  const own = fs.readFileSync(`/proc/${process.pid}/stat`, 'utf8');
  const start = own.slice(own.lastIndexOf(')') + 2).split(' ')[19];
  await fixture(socket => socket.end(JSON.stringify(sample()) + '\n'), async ({ file }) => {
    const entry = JSON.parse(fs.readFileSync(file, 'utf8'));
    // Live: this test process, with its real start time.
    fs.writeFileSync(file, JSON.stringify({ ...entry, unixPid: process.pid, unixStart: start }));
    assert.ok((await runtime.discover()).some(e => e.pid === process.pid));
    assert.equal((await runtime.snapshot(process.pid)).room, 'SYNTHETIC_TEST_ROOM');
    // Same pid, different start time = pid reuse after the game exited; the port still accepts.
    const stale = path.join(registry, 'RunnerEditor-4000000004-cccccccccccccccccccccccccccccccc.json');
    fs.writeFileSync(stale, JSON.stringify({ ...entry, pid: 4000000004, scope: 'cccccccccccccccccccccccccccccccc', unixPid: process.pid, unixStart: '1' }));
    assert.ok(!(await runtime.discover()).some(e => e.pid === 4000000004));
    assert.equal(fs.existsSync(stale), false);
    fs.writeFileSync(stale, JSON.stringify({ ...entry, pid: 4000000004, scope: 'cccccccccccccccccccccccccccccccc', unixPid: process.pid, unixStart: '1' }));
    await assert.rejects(runtime.snapshot(4000000004), /exited/);
    fs.rmSync(stale, { force: true });
  });
});
test('Wine relay registry: TCP listeners without a relay ping are never discoverable (SYNTHETIC)', { skip: WINDOWS }, async () => {
  const runtime = require(runtimePath);
  const { registry } = require('./transport-fixture.cjs');
  const net = require('node:net');
  const fake = net.createServer(socket => socket.destroy());
  await new Promise(resolve => fake.listen({ host: '127.0.0.1', port: 0 }, resolve));
  const scope = 'dddddddddddddddddddddddddddddddd';
  const pid = 4000000006;
  const file = path.join(registry, `RunnerEditor-${pid}-${scope}.json`);
  fs.writeFileSync(file, JSON.stringify({ protocol: 1, pid, scope, port: fake.address().port, token: 'd'.repeat(64) }));
  try {
    const entries = await runtime.discover();
    assert.ok(!entries.some(entry => entry.pid === pid), 'a TCP listener without the relay ping must not be listed');
  } finally {
    fs.rmSync(file, { force: true });
    await new Promise(resolve => fake.close(resolve));
  }
});
test('Wine relay: wrong-token gets no data (SYNTHETIC)', { skip: WINDOWS }, async () => {
  const runtime = require(runtimePath);
  let reached = 0;
  await fixture(socket => { reached++; socket.end(JSON.stringify(sample()) + '\n'); }, async ({ file }) => {
    const entry = JSON.parse(fs.readFileSync(file, 'utf8'));
    fs.writeFileSync(file, JSON.stringify({ ...entry, token: 'f'.repeat(64) }));
    await assert.rejects(runtime.snapshot(process.pid));
  });
  assert.equal(reached, 0);
});
module.exports = { fixture, sample };