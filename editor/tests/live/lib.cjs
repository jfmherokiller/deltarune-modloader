'use strict';
// Shared helpers for the live Tier B write checks (see README.md). They use the production
// editor/lib/runtime.cjs client, so every request goes through the same validation as the UI.
const path = require('node:path');
const fs = require('node:fs');
const { execSync } = require('node:child_process');
const r = require('../../lib/runtime.cjs');
const OUT = process.env.LIVE_OUT || process.env.TMPDIR || require('node:os').tmpdir();
// The newest discovered runtime (a {pid, scope} entry: Wine PIDs repeat across prefixes), or LIVE_PID.
async function pid() {
  if (process.env.LIVE_PID) return Number(process.env.LIVE_PID);
  const d = await r.discover(); if (!d.length) throw new Error('no runtime'); return d[d.length - 1];
}
async function all(p, query) {
  const items = []; let offset = 0, page;
  do { page = await r.inspect(p, { ...query, offset }); if (page.error) throw new Error(page.error); items.push(...page.items); offset += page.items.length; } while (page.hasMore);
  return { room: page.room, items };
}
async function field(p, target, name) {
  const res = target === 'global' ? await all(p, { kind: 'globals' }) : await all(p, { kind: 'instance', instanceId: target });
  return { room: res.room, item: res.items.find(i => i.name === name) };
}
// Read the current value, then write `value` with expected = current (what the UI does).
async function write(p, nonce, target, object, name, value, opts = {}) {
  const { room, item } = await field(p, target, name);
  if (!item) throw new Error(`no field ${name}`);
  const f = { room: opts.room ?? room, target, object: target === 'global' ? '' : object, source: item.source, name,
    type: opts.type ?? item.type, expected: opts.expected ?? item.value, value };
  const reply = await r.writeScalar(p, nonce, f, opts.requestId);
  return { before: item, reply };
}
// Optional desktop helpers (Linux, X11): xdotool for keys, DR_GAME=<dr_game.sh> for screenshots.
function window() { return execSync(`xdotool search --name '${process.env.LIVE_WINDOW || '^DELTARUNE'}' | tail -1`).toString().trim(); }
function hold(key, seconds) {
  const w = window();
  execSync(`xdotool windowactivate --sync ${w}; xdotool keydown --window ${w} ${key}; sleep ${seconds}; xdotool keyup --window ${w} ${key}`);
}
function shot(name) {
  const tool = process.env.DR_GAME;
  if (!tool || !fs.existsSync(tool)) return null;
  const file = path.join(OUT, `${name}.png`);
  execSync(`"${tool}" shot "${file}"`); return file;
}
module.exports = { r, pid, all, field, write, hold, shot, OUT };
