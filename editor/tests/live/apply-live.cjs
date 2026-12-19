'use strict';
// Live Apply live / Revert live check (ROADMAP 16) through the real Runner Studio UI against a
// running game with the current RunnerEditor.dll, a YYToolkit with ExecuteCodeObject and the
// current compiler in <game>/mods/tools/compiler. Works on VM (DELTARUNE) and YYC (Dwarf Eats
// Mountain); see README.md.
//
//   LIVE_WORKSPACE  a loose-mod folder holding the event file (never the repo, never a game's mods/)
//   LIVE_FILE       its path relative to LIVE_WORKSPACE, e.g. code/gml_Object_obj_x_Draw_0.gml
//   LIVE_EDIT       a GML file whose text replaces the buffer for the applied edit. It must set
//                   global.<LIVE_COUNTER> += 1 every time it runs (the check reads that counter).
//   LIVE_COUNTER    the counter's global name (default rs_live_hits)
//   LIVE_SCRIPT     optional: a workspace script file (2.3 `function` declarations) applied too,
//   LIVE_SCRIPT_CHECK  global set by the edited event from the script's result, LIVE_SCRIPT_EXPECT its value
//   LIVE_PID / LIVE_OUT / DR_GAME as for the other live scripts.
// It also checks a compile error (line number in Output), Revert, auto-revert on Disconnect, that
// a reconnect re-applies nothing, and the lease: a killed Studio's replacement is reverted by the
// game within the five-second lease. The workspace file must be unchanged at the end.
const path = require('node:path');
const fs = require('node:fs');
const assert = require('node:assert/strict');
const ED = path.join(__dirname, '../..');
const { launchStudio, closeStudio } = require(path.join(ED, 'scripts/studio-automation.cjs'));
const { pid, all, shot, OUT } = require('./lib.cjs');
const WS = process.env.LIVE_WORKSPACE, FILE = process.env.LIVE_FILE, EDIT = process.env.LIVE_EDIT;
const COUNTER = process.env.LIVE_COUNTER || 'rs_live_hits';
const TAG = process.env.LIVE_TAG || 'live';
if (!WS || !FILE || !EDIT) { console.error('set LIVE_WORKSPACE, LIVE_FILE and LIVE_EDIT'); process.exit(2); }
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
const report = (step, data) => console.log(JSON.stringify({ step, t: Date.now(), ...data }));
async function global(p, name) {
  const item = (await all(p, { kind: 'globals' })).items.find(i => i.name === name);
  return item ? Number(item.value) : null;
}
// Two reads a second apart: is the edited code running right now?
async function running(p) {
  const a = await global(p, COUNTER); await sleep(1200); const b = await global(p, COUNTER);
  return { before: a, after: b, running: a !== null && b !== null && b > a };
}
async function connect(page, p) {
  const choice = new RegExp(`^Inspect process ${p.pid ?? p}( \\(prefix ${p.scope ? p.scope.slice(0, 8) : ''}\\))?$`);
  await page.getByRole('button', { name: 'Connect', exact: true }).click();
  await page.locator('#runtime-dialog[open]').waitFor();
  await page.getByRole('button', { name: choice }).click();
  await page.waitForFunction(() => document.querySelector('#runtime-status').textContent === 'Connected', null, { timeout: 10000 });
}
const logText = page => page.locator('#log').innerText();
async function untilLog(page, pattern, timeout = 15000) {
  await page.waitForFunction(source => new RegExp(source).test(document.querySelector('#log').textContent), pattern.source, { timeout });
  return (await logText(page)).split('\n').filter(line => pattern.test(line)).at(-1);
}
async function setBuffer(page, text) { await page.evaluate(value => ace.edit('code-editor').setValue(value, -1), text); }
(async () => {
  const p = await pid();
  const original = fs.readFileSync(path.join(WS, FILE), 'utf8');
  const edited = fs.readFileSync(EDIT, 'utf8');
  report('start', { pid: p.pid ?? p, file: FILE, counter: COUNTER });
  let ui = await launchStudio({ args: [`--workspace=${WS}`] });
  let { app, page } = ui;
  page.on('pageerror', e => report('renderer-exception', { error: String(e) }));
  try {
    await page.locator(`[data-path="${FILE}"]`).click();
    await connect(page, p);
    // liveCode only becomes true once the in-game compiler is ready.
    await page.waitForFunction(() => !document.querySelector('#apply').disabled, null, { timeout: 90000 });
    report('liveCode', { details: await page.locator('#runtime-details').innerText() });
    const base = await running(p);
    report('baseline', base); assert.equal(base.running, false, 'the edit must not be running before Apply');
    shot(`${TAG}-0-original`);

    // 1. compile error: line number in Output, nothing applied
    const broken = edited.split('\n'); broken.splice(1, 0, 'this is not = = gml'); await setBuffer(page, broken.join('\n'));
    page.once('dialog', d => { report('authorization-dialog', { message: d.message() }); d.accept(); });
    await page.getByRole('button', { name: 'Apply live', exact: true }).click();
    const compileError = await untilLog(page, /failed|Apply live/);
    report('compile-error', { line: compileError, annotations: await page.evaluate(() => ace.edit('code-editor').session.getAnnotations()) });
    assert.match(compileError, /line 2/);
    assert.equal((await running(p)).running, false);

    // 2. Apply the edit: it runs in the game
    await setBuffer(page, edited);
    await page.getByRole('button', { name: 'Apply live', exact: true }).click();
    report('applied', { line: await untilLog(page, /Applied live:/, 30000) });
    const on = await running(p); report('after-apply', on); assert.ok(on.running, 'edited event runs after Apply live');
    report('screenshot', { file: shot(`${TAG}-1-applied`) });
    if (process.env.LIVE_SCRIPT) {
      await page.locator(`[data-path="${process.env.LIVE_SCRIPT}"]`).click();
      await page.getByRole('button', { name: 'Apply live', exact: true }).click();
      report('script-applied', { line: await untilLog(page, /Applied live: gml_Script_/, 30000) });
      await sleep(1000);
      const value = (await all(p, { kind: 'globals' })).items.find(i => i.name === process.env.LIVE_SCRIPT_CHECK);
      report('script-result', { value: value?.value });
      assert.equal(String(value?.value).replace(/^"|"$/g, ''), process.env.LIVE_SCRIPT_EXPECT);
      await page.getByRole('button', { name: 'Revert live', exact: true }).click();
      report('script-reverted', { line: await untilLog(page, /Reverted live: gml_Script_/) });
      await page.locator(`[data-path="${FILE}"]`).click();
    }

    // 3. Revert: the original code runs again
    await page.getByRole('button', { name: 'Revert live', exact: true }).click();
    report('reverted', { line: await untilLog(page, /Reverted live: gml_Object_/) });
    const off = await running(p); report('after-revert', off); assert.equal(off.running, false, 'original runs after Revert');
    report('screenshot', { file: shot(`${TAG}-2-reverted`) });

    // 4. Disconnect reverts; reconnect re-applies nothing
    await page.getByRole('button', { name: 'Apply live', exact: true }).click(); // still authorized on this connection
    await untilLog(page, /Applied live:/, 30000);
    assert.ok((await running(p)).running);
    await page.getByRole('button', { name: 'Disconnect', exact: true }).click();
    report('disconnect', { line: await untilLog(page, /on disconnect/) });
    const afterDisconnect = await running(p); report('after-disconnect', afterDisconnect); assert.equal(afterDisconnect.running, false);
    await connect(page, p); await sleep(2500);
    const afterReconnect = await running(p); report('after-reconnect', afterReconnect); assert.equal(afterReconnect.running, false);

    // 5. Lease: kill Studio while a replacement is applied; the game reverts it by itself
    page.once('dialog', d => d.accept()); // a new connection asks again
    await page.getByRole('button', { name: 'Apply live', exact: true }).click();
    await untilLog(page, /Applied live:/, 30000);
    assert.ok((await running(p)).running);
    app.process().kill('SIGKILL'); // close() below only removes the temporary profile
    const killedAt = Date.now();
    let reverted = null;
    while (Date.now() - killedAt < 15000) { if (!(await running(p)).running) { reverted = Date.now() - killedAt; break; } }
    report('lease', { revertedWithinMs: reverted }); assert.ok(reverted !== null && reverted < 9000, 'lease expiry reverted the replacement');

    assert.equal(fs.readFileSync(path.join(WS, FILE), 'utf8'), original, 'the workspace file is unchanged');
    report('pass', {});
  } catch (error) {
    report('fail', { error: String(error && error.stack || error), log: ui ? await logText(page).catch(() => '') : '' });
    process.exitCode = 1;
  } finally { if (ui) await ui.close().catch(() => closeStudio(app).catch(() => {})); }
})();
