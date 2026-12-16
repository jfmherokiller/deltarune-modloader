'use strict';
// Tier B VM: global writes for each scalar type, GML observation via tierb_obs, restore.
const { r, pid, field, write, shot } = require('./lib.cjs');
const sleep = ms => new Promise(res => setTimeout(res, ms));
(async () => {
  const p = await pid();
  const s = await r.session(p);
  console.log('session', s.runnerType, s.writeScalars);
  const cases = [
    ['tierb_real', '-273.25'],
    ['tierb_i32', '-2147483648'],
    ['tierb_i64', '9007199254740993'], // 2^53+1: not representable as a double, proves int64 exactness
    ['tierb_bool', 'false'],
    ['tierb_str', 'héllo wörld ☃ "q" %20'],
  ];
  const originals = {};
  for (const [name, value] of cases) {
    const { before, reply } = await write(p, s.nonce, 'global', '', name, value);
    originals[name] = before.value;
    console.log(name, before.type, JSON.stringify(before.value), '->', JSON.stringify(value), '|', reply.outcome, reply.code, 'matches', reply.matches,
      'after', JSON.stringify(reply.after), reply.backend, reply.error ?? '');
  }
  await sleep(300); shot('live-globals');
  console.log('GML obs:', (await field(p, 'global', 'tierb_obs')).item.value);
  for (const [name] of cases) { const f = (await field(p, 'global', name)).item; console.log('refresh', name, f.type, JSON.stringify(f.value)); }
  // Restore (the editor's Undo is the same guarded write with expected = our readback).
  for (const [name] of cases) {
    const { reply } = await write(p, s.nonce, 'global', '', name, originals[name]);
    console.log('restore', name, reply.outcome, reply.code ?? '', JSON.stringify(reply.after));
  }
  await sleep(300);
  console.log('GML obs:', (await field(p, 'global', 'tierb_obs')).item.value);
})().catch(e => { console.error('ERR', e); process.exit(1); });
