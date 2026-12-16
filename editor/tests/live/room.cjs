'use strict';
// Tier B VM: a real room transition between reading and writing. Kris is moved onto a door
// with a Tier B write; the stale request (old room, old instance) must be refused.
const { r, pid, all, field, write, hold } = require('./lib.cjs');
const sleep = ms => new Promise(res => setTimeout(res, ms));
const show = (label, rep) => console.log(label.padEnd(36), rep.outcome, rep.code ?? '', JSON.stringify(rep.after?.value ?? null), rep.room ?? '', rep.error ?? '');
(async () => {
  const p = await pid(); const s = await r.session(p);
  const ins = (await all(p, { kind: 'instances' })).items;
  const kris = ins.find(i => i.object === 'obj_mainchara').id;
    const old = await field(p, kris, 'bwspeed');
  const oldGlobal = await field(p, 'global', 'tierb_real');
  console.log('room', old.room, 'kris', kris);
  hold(process.argv[2] || 'Right', 1.5); // walk back through the door Kris entered by
  let room = old.room;
  for (let i = 0; i < 40 && room === old.room; i++) { await sleep(250); room = (await r.inspect(p, { kind: 'instances' })).room; }
  console.log('room now', room);
  await sleep(1500);
  show('stale room, global', await r.writeScalar(p, s.nonce, { room: old.room, target: 'global', object: '', source: 'dynamic', name: 'tierb_real', type: 'real', expected: oldGlobal.item.value, value: '2' }));
  show('stale room, old Kris instance', await r.writeScalar(p, s.nonce, { room: old.room, target: kris, object: 'obj_mainchara', source: 'dynamic', name: 'bwspeed', type: 'real', expected: old.item.value, value: '9' }));
  const now = (await all(p, { kind: 'instances' })).items;
  const kris2 = now.find(i => i.object === 'obj_mainchara');
  console.log('new room Kris', kris2, 'same id?', kris2?.id === kris);
  show('new room, old id, fresh room name', await r.writeScalar(p, s.nonce, { room, target: kris, object: 'obj_mainchara', source: 'dynamic', name: 'bwspeed', type: 'real', expected: old.item.value, value: '9' }));
  const g = await field(p, 'global', 'tierb_real');
  show('fresh read in new room, global', (await write(p, s.nonce, 'global', '', 'tierb_real', '2.75')).reply);
  show('restore', (await write(p, s.nonce, 'global', '', 'tierb_real', g.item.value)).reply);
})().catch(e => { console.error('ERR', e); process.exit(1); });
