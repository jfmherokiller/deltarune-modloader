'use strict';
// SYNTHETIC end-to-end UI test for Tier B scalar writes (ROADMAP 13). The three endpoints
// (telemetry, inspector, mutate) are fixtures in this process; no game is installed or
// launched. Live application on VM and YYC is verified separately (LIVE_INSPECTOR_PLAN.md).
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs/promises');
const os = require('node:os');
const path = require('node:path');
const net = require('node:net');
const { _electron: electron } = require('playwright');
const { listenChannel } = require('./transport-fixture.cjs');
const { electronPath } = require('../scripts/electron-path.cjs');
const NONCE = 'fedcba9876543210fedcba9876543210';

// One fake runner: values live here, and the mutate endpoint enforces the same guards the
// native writer does (session nonce, room, expected value, type) so the UI's handling of each
// verdict is exercised.
async function syntheticRunner(pid = process.pid) {
  const state = { room: 'SYNTHETIC_write_room', writes: [], commands: [], sockets: new Set(), runnerType: 'vm',
    globals: { gold: ['real', '10'], hp_max: ['int32', '90'], fixture_flag: ['bool', 'false'], party_name: ['string', 'Kris'],
      inventory: ['array', '[array]'] },
    instance: { x: ['real', '12.5', 'builtin'], id: ['int32', '100001', 'builtin'], label: ['string', 'player'] } };
  const row = (name, [type, value, source = 'dynamic']) => {
    const writable = ['real', 'int32', 'int64', 'bool', 'string'].includes(type) && !(source === 'builtin' && name === 'id');
    return writable ? { name, type, value, source, readOnly: false } : { name, type, value, source, readOnly: true, reason: name === 'id' ? 'Built-in has no verified scalar setter' : 'Type is not a Tier B scalar' };
  };
  const track = socket => { state.sockets.add(socket); socket.on('close', () => state.sockets.delete(socket)); socket.on('error', () => {}); };
  const telemetry = net.createServer(socket => { track(socket); socket.end(JSON.stringify({ protocol: 1, pid, room: state.room, events: 3, ageMs: 0, sampledAt: Date.now(),
    runnerType: state.runnerType, capabilities: { inspect: true, inspectVariables: true, writeScalars: true, writeBuiltins: true, liveCode: false, liveAssets: false } }) + '\n'); });
  const lineServer = handler => net.createServer(socket => {
    track(socket); let text = '';
    socket.on('data', chunk => { text += chunk; if (text.includes('\n')) { state.commands.push(text); handler(socket, text); } });
  });
  const inspector = lineServer((socket, line) => {
    const [kind, a, b] = line.trim().split(' ');
    const target = kind === 'instance' ? Number(a) : null, offset = Number(kind === 'instance' ? b : a);
    const items = kind === 'globals' ? Object.entries(state.globals).map(([n, v]) => row(n, v))
      : kind === 'instances' ? [{ id: 100001, object: 'obj_fixture_player' }] : Object.entries(state.instance).map(([n, v]) => row(n, v));
    socket.end(JSON.stringify({ protocol: 2, pid, kind, target, offset, items: items.slice(offset, offset + 64), hasMore: false,
      room: state.room, ageMs: 0, sampledAt: Date.now(), error: null }) + '\n');
  });
  const results = new Map();
  const mutate = lineServer((socket, line) => {
    const parts = line.trim().split(' ');
    const send = value => socket.end(JSON.stringify({ protocol: 3, pid, sampledAt: Date.now(), ...value }) + '\n');
    if (parts[0] === 'session') return send({ op: 'session', nonce: NONCE, runnerType: state.runnerType, writeScalars: true, writeBuiltins: true, error: null });
    const [op, nonce, request] = parts;
    const base = { op, request, duplicate: false, before: null, after: null, matches: false, backend: 'vm/gml-variable', runnerType: state.runnerType, room: state.room, code: null, error: null };
    if (nonce !== NONCE) return send({ ...base, outcome: 'rejected', code: 'session', error: 'Session nonce does not match this process; reconnect' });
    if (op === 'status') return send(results.get(request) || { ...base, outcome: 'unknown', code: 'notFound', error: 'No record' });
    const decode = token => decodeURIComponent(token.slice(1));
    const [, , , roomToken, target, , , nameToken, type, expectedToken, valueToken] = parts;
    const name = decode(nameToken), expected = decode(expectedToken), value = decode(valueToken);
    const table = target === 'global' ? state.globals : state.instance;
    const current = table[name];
    const reject = (code, error) => { const r = { ...base, outcome: 'rejected', code, error, before: current ? { type: current[0], value: current[1] } : null }; results.set(request, r); send(r); };
    if (decode(roomToken) !== state.room) return reject('room', 'Room changed since the value was read; refresh');
    if (!current) return reject('target', 'Variable no longer exists; refresh');
    if (current[0] !== type || current[1] !== expected) return reject('stale', 'Value changed in the game since it was read; refresh');
    const before = { type: current[0], value: current[1] };
    current[1] = name === 'hp_max' && Number(value) > 999 ? '999' : value; // a game-side clamp
    state.writes.push({ target, name, value });
    const r = { ...base, outcome: 'applied', before, after: { type: current[0], value: current[1] }, matches: current[1] === value, code: current[1] === value ? null : 'readback' };
    results.set(request, r); send(r);
  });
  const servers = [telemetry, inspector, mutate];
  const stop = server => new Promise(resolve => server.listening ? server.close(resolve) : resolve());
  await listenChannel(telemetry, 'snapshot', pid);
  await listenChannel(inspector, 'inspect', pid);
  await listenChannel(mutate, 'mutate', pid);
  return { pid, state, stopTelemetry: () => stop(telemetry), async close() { for (const s of state.sockets) s.destroy(); await Promise.all(servers.map(stop)); } };
}
async function launchUi() {
  const profile = await fs.mkdtemp(path.join(process.env.TMPDIR || os.tmpdir(), 'runner-writes-ui-'));
  const app = await electron.launch({ executablePath: await electronPath(), args: [path.resolve(__dirname, '..'), `--user-data-dir=${profile}`] });
  const page = await app.firstWindow(); await page.waitForLoadState('load'); page.setDefaultTimeout(8000);
  return { app, page, async close() { await app.close(); await fs.rm(profile, { recursive: true, force: true }); } };
}
const valueCell = (page, name) => page.locator('#runtime-fields tbody tr').filter({ has: page.locator('td:first-child', { hasText: new RegExp(`^${name}$`) }) }).locator('td:last-child');

test('scalar edits: explicit enable, Enter applies with readback, Escape discards, invalid and stale are refused', { timeout: 60000 }, async () => {
  const runner = await syntheticRunner(); let ui;
  try {
    ui = await launchUi(); const { page } = ui;
    await page.getByRole('button', { name: 'Connect', exact: true }).click();
    await page.locator('#runtime-dialog[open]').waitFor();
    await page.getByRole('button', { name: `Inspect process ${runner.pid}`, exact: true }).click();
    await page.waitForFunction(() => document.querySelector('#runtime-status').textContent === 'Connected');
    await page.getByRole('button', { name: 'Runtime Explorer', exact: true }).click();
    await valueCell(page, 'gold').waitFor();
    // Read-only until the user explicitly enables writes for this connection.
    assert.equal(await page.locator('#runtime-write-badge').innerText(), 'Read-only');
    assert.match(await page.locator('#runtime-details').innerText(), /Mode\s+Read-only inspection/);
    assert.equal(await page.locator('#workspace-mode').innerText(), 'Runtime · read-only');
    assert.equal(await page.locator('#runtime-fields td.editable').count(), 0);
    await page.getByRole('button', { name: 'Enable writes…', exact: true }).click();
    await page.getByRole('button', { name: 'Cancel', exact: true }).click();
    assert.equal(await page.locator('#runtime-write-badge').innerText(), 'Read-only');
    assert.ok(!runner.state.commands.includes('session\n'));
    await page.getByRole('button', { name: 'Enable writes…', exact: true }).click();
    assert.match(await page.locator('#runtime-write-dialog').innerText(), /autosave/);
    await page.locator('#runtime-write-confirm').click();
    await page.waitForFunction(() => document.querySelector('#runtime-write-badge').textContent === 'Writes enabled · VM');
    await page.waitForFunction(() => document.querySelector('#workspace-mode').textContent === 'Runtime · writes enabled');
    assert.match(await page.locator('#runtime-details').innerText(), /Mode\s+Writes enabled/);
    assert.equal(await page.locator('#workspace-mode').innerText(), 'Runtime · writes enabled');
    // Out-of-scope types stay read-only.
    assert.equal(await valueCell(page, 'inventory').getAttribute('class'), 'runtime-value');
    assert.match(await valueCell(page, 'inventory').getAttribute('title'), /not a Tier B scalar/);
    assert.equal(await page.locator('#runtime-fields td.editable').count(), 4);
    // Escape discards without sending anything.
    await valueCell(page, 'gold').dblclick();
    const input = page.getByRole('textbox', { name: 'New value for gold', exact: true });
    await input.fill('55'); await input.press('Escape');
    assert.equal(await valueCell(page, 'gold').innerText(), '10');
    // Invalid text is refused in the editor and never sent.
    await valueCell(page, 'gold').dblclick();
    await input.fill('lots');
    assert.equal(await input.getAttribute('aria-invalid'), 'true');
    await input.press('Enter');
    assert.equal(await input.isVisible(), true);
    assert.equal(runner.state.writes.length, 0);
    // Enter applies; the cell shows the runner's readback and history records it.
    await input.fill('250'); await input.press('Enter');
    await page.waitForFunction(() => [...document.querySelectorAll('#runtime-fields tbody tr')].some(r => r.cells[0].textContent === 'gold' && r.cells[3].textContent === '250' && !r.cells[3].querySelector('input')));
    assert.deepEqual(runner.state.writes, [{ target: 'global', name: 'gold', value: '250' }]);
    assert.match(await page.locator('#runtime-write-status').innerText(), /gold = 250 \(read back\)/);
    assert.match(await page.locator('#runtime-history').innerText(), /gold: 10 → requested 250 → 250 · applied/);
    // The next refresh reads the new value from the "game".
    await page.getByRole('button', { name: 'Refresh fields', exact: true }).click();
    await page.waitForFunction(() => [...document.querySelectorAll('#runtime-fields tbody tr')].some(r => r.cells[0].textContent === 'gold' && r.cells[3].textContent === '250'));
    // Keyboard: Enter on a focused cell starts editing. A clamp is reported as a readback difference.
    await valueCell(page, 'hp_max').focus(); await page.keyboard.press('Enter');
    await page.getByRole('textbox', { name: 'New value for hp_max', exact: true }).fill('5000');
    await page.keyboard.press('Enter');
    await page.waitForFunction(() => document.querySelector('#runtime-write-status').textContent.includes('game holds 999'));
    assert.equal(await valueCell(page, 'hp_max').innerText(), '999');
    // Conditional undo restores the earlier value while it is unchanged.
    await page.getByRole('button', { name: 'Undo gold to 10', exact: true }).click();
    await page.waitForFunction(() => [...document.querySelectorAll('#runtime-fields tbody tr')].some(r => r.cells[0].textContent === 'gold' && r.cells[3].textContent === '10'));
    assert.equal(await page.getByRole('button', { name: 'Undo gold to 10', exact: true }).innerText(), 'Undone');
    // A value that changed in the game since it was read is refused as stale, and shown.
    runner.state.globals.party_name[1] = 'Susie';
    await valueCell(page, 'party_name').dblclick();
    await page.getByRole('textbox', { name: 'New value for party_name', exact: true }).fill('Ralsei');
    await page.keyboard.press('Enter');
    await page.waitForFunction(() => document.querySelector('#runtime-write-status').textContent.includes('not written: Value changed in the game'));
    assert.equal(runner.state.globals.party_name[1], 'Susie');
    assert.match(await page.locator('#runtime-fields tr.write-stale').innerText(), /party_name/);
    // Layout: the history never slides under the explorer footer (the panel grows and the explorer
    // scrolls instead), and the field list keeps its own scroll box rather than expanding.
    const layout = await page.evaluate(() => {
      const content = document.querySelector('#runtime-content'), table = document.querySelector('#runtime-fields').closest('.runtime-table-scroll');
      return { overflow: content.scrollHeight - content.clientHeight, table: table.getBoundingClientRect().height };
    });
    assert.ok(layout.overflow <= 1, `runtime content overflows its box by ${layout.overflow}px`);
    assert.ok(layout.table >= 159, `field table is only ${layout.table}px tall`);
    // Builtins on an instance go through the same editor.
    await page.getByRole('button', { name: 'Instances', exact: true }).click();
    await page.getByRole('button', { name: 'Inspect instance 100001', exact: true }).click();
    await valueCell(page, 'x').waitFor();
    assert.equal(await valueCell(page, 'id').getAttribute('class'), 'runtime-value');
    await valueCell(page, 'x').dblclick();
    await page.getByRole('textbox', { name: 'New value for x', exact: true }).fill('40');
    await page.keyboard.press('Enter');
    await page.waitForFunction(() => [...document.querySelectorAll('#runtime-fields tbody tr')].some(r => r.cells[0].textContent === 'x' && r.cells[3].textContent === '40'));
    assert.deepEqual(runner.state.writes.at(-1), { target: '100001', name: 'x', value: '40' });
    assert.match(runner.state.commands.at(-1), /^write [0-9a-f]{32} [0-9a-f-]{36} =SYNTHETIC_write_room 100001 =obj_fixture_player builtin =x real =12.5 =40\n$/);
    // Disabling writes returns both Runtime labels to read-only without disconnecting.
    await page.getByRole('button', { name: 'Disable writes', exact: true }).click();
    assert.equal(await page.locator('#runtime-write-badge').innerText(), 'Read-only');
    assert.match(await page.locator('#runtime-details').innerText(), /Mode\s+Read-only inspection/);
    assert.equal(await page.locator('#workspace-mode').innerText(), 'Runtime · read-only');
    // Disconnecting ends the write session and history.
    await page.getByRole('button', { name: 'Disconnect', exact: true }).click();
    assert.equal(await page.locator('#runtime-write-badge').innerText(), 'Read-only');
    assert.equal(await page.locator('#runtime-history').isVisible(), false);
  } finally { if (ui) await ui.close(); await runner.close(); }
});
