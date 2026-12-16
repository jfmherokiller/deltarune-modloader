'use strict';
// Tier B VM edge cases: invalid input (editor + runner), type mismatch, stale, destroyed
// instance, reused ID / wrong object, room mismatch, session, duplicate + rapid writes.
const net = require('node:net');
const fs = require('node:fs');
const os = require('node:os');
const { r, pid, all, field, write } = require('./lib.cjs');
const path = require('node:path');
const sleep = ms => new Promise(res => setTimeout(res, ms));
const show = (label, rep) => console.log(label.padEnd(44), rep.outcome, rep.code ?? '', rep.duplicate ? 'DUP' : '', JSON.stringify(rep.after?.value ?? null), rep.error ?? '');
function raw(p, line) { // bypasses the JS validators: what the runner itself accepts
  const e = JSON.parse(fs.readFileSync(path.join(r.registryDir(), `RunnerEditor-${p}.json`)));
  return new Promise(res => {
    const s = net.createConnection({ host: '127.0.0.1', port: e.port }, () => s.write(`RUNNER-RELAY/1 ${e.token} mutate\n${line}`));
    let d = ''; s.on('data', c => { d += c; if (d.includes('\n')) { s.destroy(); res(d.trim()); } });
    s.on('close', () => res(d.trim() || '(closed, no reply)')); s.on('error', err => res('error ' + err.message));
    setTimeout(() => { s.destroy(); res(d.trim() || '(timeout)'); }, 3000);
  });
}
const enc = t => '=' + [...Buffer.from(t)].map(b => /[A-Za-z0-9._~-]/.test(String.fromCharCode(b)) ? String.fromCharCode(b) : '%' + b.toString(16).toUpperCase().padStart(2, '0')).join('');
(async () => {
  const p = await pid(); const s = await r.session(p);
  const g = n => field(p, 'global', n);
  const room = (await g('tierb_real')).room;
  // 1. Invalid input refused in the editor before sending
  for (const [type, value] of [['real', 'abc'], ['real', 'NaN'], ['real', '1e999'], ['int32', '2147483648'], ['int32', '1.5'], ['int64', '9223372036854775808'], ['bool', '1'], ['string', 'x'.repeat(512)]]) {
    try { await r.writeScalar(p, s.nonce, { room, target: 'global', object: '', source: 'dynamic', name: 'tierb_real', type, expected: '1.5', value }); console.log('editor accepted?!', type, value); }
    catch (e) { console.log(`editor refuses ${type} ${JSON.stringify(value.slice(0, 20))}:`, e.message); }
  }
  // 2. Invalid input sent raw: the runner's own strict parse
  const w = (name, type, expected, value, extra = {}) => `write ${s.nonce} ${extra.id ?? 'raw-' + Math.random().toString(36).slice(2)} ${enc(extra.room ?? room)} ${extra.target ?? 'global'} ${enc(extra.object ?? '')} ${extra.source ?? 'dynamic'} ${enc(name)} ${type} ${enc(expected)} ${enc(value)}\n`;
  console.log('raw real "abc"            ', await raw(p, w('tierb_real', 'real', '1.5', 'abc')));
  console.log('raw int32 overflow        ', await raw(p, w('tierb_i32', 'int32', '123456', '2147483648')));
  console.log('raw bool "yes"            ', await raw(p, w('tierb_bool', 'bool', 'true', 'yes')));
  console.log('raw malformed line        ', await raw(p, `write ${s.nonce} x1 garbage\n`));
  console.log('raw unknown op            ', await raw(p, `eval ${s.nonce} x2 1+1\n`));
  console.log('raw builtin on global     ', await raw(p, w('x', 'real', '0', '1', { source: 'builtin' })));
  // 3. Type mismatches (field keeps its own type; a request claiming another type is stale)
  show('real field sent as int32', await r.writeScalar(p, s.nonce, { room, target: 'global', object: '', source: 'dynamic', name: 'tierb_real', type: 'int32', expected: '1.5', value: '2' }).catch(e => ({ outcome: 'editor-refused', error: e.message })));
  show('real field sent as int32 (expected "1")', JSON.parse(await raw(p, w('tierb_real', 'int32', '1', '2'))));
  show('int32 field sent as real', await r.writeScalar(p, s.nonce, { room, target: 'global', object: '', source: 'dynamic', name: 'tierb_i32', type: 'real', expected: '123456', value: '2' }));
  show('string field sent as bool', await r.writeScalar(p, s.nonce, { room, target: 'global', object: '', source: 'dynamic', name: 'tierb_str', type: 'bool', expected: 'hello', value: 'true' }));
  show('read-only type (reference)', JSON.parse(await raw(p, w('tierb_inst', 'real', '[opaque reference]', '1'))));
  // 4. Stale: value the game changes every frame
  const hits = (await g('tierb_hits')).item.value; await sleep(100);
  show('stale (tierb_hits changes per step)', await r.writeScalar(p, s.nonce, { room, target: 'global', object: '', source: 'dynamic', name: 'tierb_hits', type: 'real', expected: hits, value: '0' }));
  // 5. Room mismatch
  show('room mismatch', await r.writeScalar(p, s.nonce, { room: 'room_other', target: 'global', object: '', source: 'dynamic', name: 'tierb_real', type: 'real', expected: '1.5', value: '2' }));
  // 6. Session
  show('wrong nonce', await r.writeScalar(p, 'f'.repeat(32), { room, target: 'global', object: '', source: 'dynamic', name: 'tierb_real', type: 'real', expected: '1.5', value: '2' }));
  // 7. Missing instance / wrong object for a live id / builtin not in the list
  const ins = (await all(p, { kind: 'instances' })).items;
  const kris = ins.find(i => i.object === 'obj_mainchara').id;
  show('nonexistent instance id 99999', await r.writeScalar(p, s.nonce, { room, target: 99999, object: 'obj_mainchara', source: 'builtin', name: 'x', type: 'real', expected: '0', value: '1' }));
  const kx = (await field(p, kris, 'x')).item.value;
  show('live id, wrong object name', await r.writeScalar(p, s.nonce, { room, target: kris, object: 'obj_npc_sign', source: 'builtin', name: 'x', type: 'real', expected: kx, value: '1' }));
  show('read-only builtin sprite_index', JSON.parse(await raw(p, w('sprite_index', 'real', (await field(p, kris, 'sprite_index')).item.value, '1', { target: kris, object: 'obj_mainchara', source: 'builtin' }))));
  show('missing dynamic var', JSON.parse(await raw(p, w('no_such_var_tierb', 'real', '0', '1', { target: kris, object: 'obj_mainchara' }))));
  // 8. Destroyed instance: select the marker, let the game destroy it (via a Tier B bool write), then write
  const marker = ins.find(i => i.object === 'obj_marker');
  if (marker) {
    const mv = (await field(p, marker.id, 'tierb_val')).item.value;
    show('kill marker (global.tierb_kill=true)', (await write(p, s.nonce, 'global', '', 'tierb_kill', 'true')).reply);
    await sleep(200);
    console.log('  marker still listed?', (await all(p, { kind: 'instances' })).items.some(i => i.id === marker.id));
    show('write to destroyed marker', await r.writeScalar(p, s.nonce, { room, target: marker.id, object: 'obj_marker', source: 'dynamic', name: 'tierb_val', type: 'real', expected: mv, value: '7' }));
    show('write to destroyed marker (builtin)', await r.writeScalar(p, s.nonce, { room, target: marker.id, object: 'obj_marker', source: 'builtin', name: 'x', type: 'real', expected: '0', value: '7' }));
    show('un-kill (tierb_kill=false)', (await write(p, s.nonce, 'global', '', 'tierb_kill', 'false')).reply);
  } else console.log('no obj_marker in room');
  // 9. Duplicate request ID: same write 5x in parallel and sequentially -> applied once
  const dupField = { room, target: 'global', object: '', source: 'dynamic', name: 'tierb_real', type: 'real', expected: '1.5', value: '2.5' };
  const reps = await Promise.all([...Array(5)].map(() => r.writeScalar(p, s.nonce, dupField, 'dup-test-1')));
  reps.forEach((x, i) => show(`same request id #${i}`, x));
  show('same request id again later', await r.writeScalar(p, s.nonce, dupField, 'dup-test-1'));
  show('status of dup-test-1', await r.writeStatus(p, s.nonce, 'dup-test-1'));
  show('status of never-sent id', await r.writeStatus(p, s.nonce, 'never-sent-1'));
  // 10. Rapid successive Enter presses (distinct ids, same expected): only the first applies
  const rapid = await Promise.all(['3.5', '4.5', '5.5', '6.5', '7.5', '8.5', '9.5', '10.5'].map(v => r.writeScalar(p, s.nonce, { ...dupField, expected: '2.5', value: v })));
  rapid.forEach((x, i) => show(`rapid #${i}`, x));
  // 11. Rapid sequential chain (each expects the previous readback): 50 writes
  let cur = (await g('tierb_real')).item.value, ok = 0, t0 = Date.now();
  for (let i = 0; i < 50; i++) { const x = await r.writeScalar(p, s.nonce, { ...dupField, expected: cur, value: String(100 + i) }); if (x.outcome === 'applied' && x.matches) { ok++; cur = x.after.value; } else show(`chain #${i}`, x); }
  console.log(`chain: ${ok}/50 applied in ${Date.now() - t0} ms; final ${cur}; GML obs:`, (await g('tierb_obs')).item.value);
  show('restore tierb_real', (await write(p, s.nonce, 'global', '', 'tierb_real', '1.5')).reply);
  // 12. Huge string
  show('string 511 bytes', (await write(p, s.nonce, 'global', '', 'tierb_str', 'é'.repeat(255) + 'x')).reply);
  show('restore string', (await write(p, s.nonce, 'global', '', 'tierb_str', 'hello')).reply);
})().catch(e => { console.error('ERR', e); process.exit(1); });
