'use strict';
// Tier B VM: instance dynamic variables and the 15 writable builtins on obj_mainchara.
const { r, pid, all, field, write, hold, shot } = require('./lib.cjs');
const sleep = ms => new Promise(res => setTimeout(res, ms));
const log = (label, x) => console.log(label, x.before.type, JSON.stringify(x.before.value), '|', x.reply.outcome, x.reply.code ?? '', 'matches', x.reply.matches,
  'after', JSON.stringify(x.reply.after?.value), x.reply.backend ?? '', x.reply.error ?? '');
(async () => {
  const p = await pid(); const s = await r.session(p);
  const ins = (await all(p, { kind: 'instances' })).items;
  const id = o => ins.find(i => i.object === o)?.id;
  const kris = id('obj_mainchara');
  // ---- instance dynamic variables
  const dyn = [
    ['obj_marker', 'tierb_val', '-0.125'],
    ['obj_mainchara', 'bwspeed', '12'],
    ['obj_caterpillarchara', 'name', 'susie'],
    ['obj_ch2_city01', 'noellejoin', 'true'],
    ['obj_savepoint', 'mydialoguer', '-9223372036854775808'],
  ];
  const undo = [];
  for (const [o, name, value] of dyn) {
    const x = await write(p, s.nonce, id(o), o, name, value); log(`dyn ${o}.${name} -> ${value}`, x);
    if (x.reply.outcome === 'applied') undo.push([id(o), o, name, x.before.value]);
  }
  await sleep(200);
  for (const [t, o, name] of undo) console.log('refresh', o, name, JSON.stringify((await field(p, t, name)).item.value));
  // bwspeed is Kris's walk speed: hold Right and measure.
  const x0 = Number((await field(p, kris, 'x')).item.value);
  hold('Right', 0.5);
  await sleep(200);
  const x1 = Number((await field(p, kris, 'x')).item.value);
  console.log('walk 0.5s with bwspeed=12: dx', x1 - x0);
  for (const [t, o, name, value] of undo.reverse()) { const x = await write(p, s.nonce, t, o, name, value); log(`undo ${o}.${name}`, x); }
  const x2 = Number((await field(p, kris, 'x')).item.value);
  hold('Left', 0.5);
  await sleep(200);
  console.log('walk 0.5s with bwspeed restored: dx', Number((await field(p, kris, 'x')).item.value) - x2);
  // ---- builtins (visual set, screenshot, restore)
  const visual = [['x', '300'], ['y', '230'], ['depth', '-5000'], ['image_xscale', '4'], ['image_yscale', '1'], ['image_angle', '45'],
    ['image_alpha', '0.5'], ['image_blend', '255'], ['image_index', '2'], ['image_speed', '0.25']];
  const restore = [];
  for (const [name, value] of visual) {
    const x = await write(p, s.nonce, kris, 'obj_mainchara', name, value); log(`builtin ${name} -> ${value}`, x);
    if (x.reply.outcome === 'applied') restore.push([name, x.before.value]);
  }
  await sleep(300); shot('live-builtins');
  for (const [name] of restore) console.log('refresh', name, (await field(p, kris, name)).item.value);
  for (const [name, value] of restore.reverse()) {
    let x = await write(p, s.nonce, kris, 'obj_mainchara', name, value);
    log(`restore ${name}`, x);
  }
  // visible: hide, screenshot, show
  let v = await write(p, s.nonce, kris, 'obj_mainchara', 'visible', '0'); log('builtin visible -> 0', v);
  await sleep(300); shot('live-invisible');
  v = await write(p, s.nonce, kris, 'obj_mainchara', 'visible', v.before.value); log('restore visible', v);
  // motion: each separately, observe x/y drift, then stop the instance.
  for (const [name, value] of [['hspeed', '3'], ['vspeed', '-2'], ['speed', '2'], ['direction', '180']]) {
    const before = (await all(p, { kind: 'instance', instanceId: kris })).items;
    const get = (items, n) => items.find(i => i.name === n).value;
    const m = await write(p, s.nonce, kris, 'obj_mainchara', name, value); log(`builtin ${name} -> ${value}`, m);
    await sleep(400);
    const after = (await all(p, { kind: 'instance', instanceId: kris })).items;
    console.log(`  observed: x ${get(before, 'x')}->${get(after, 'x')} y ${get(before, 'y')}->${get(after, 'y')} speed ${get(after, 'speed')} dir ${get(after, 'direction')} hs ${get(after, 'hspeed')} vs ${get(after, 'vspeed')}`);
    // stop: speed back to 0 (guarded: expected = current)
    const st = await write(p, s.nonce, kris, 'obj_mainchara', 'speed', '0'); log('  stop speed=0', st);
    if (name === 'direction') { const d = await write(p, s.nonce, kris, 'obj_mainchara', 'direction', get(before, 'direction')); log('  restore direction', d); }
  }
  const xb = await write(p, s.nonce, kris, 'obj_mainchara', 'x', '361'); log('put Kris back x', xb);
  const yb = await write(p, s.nonce, kris, 'obj_mainchara', 'y', '189'); log('put Kris back y', yb);
})().catch(e => { console.error('ERR', e); process.exit(1); });
