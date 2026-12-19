'use strict';
// Live Runner Studio UI against the running VM game: Enable writes, inline edit, readback,
// refresh, GML observation, Undo, an instance builtin, and reconnect dropping write access.
const path = require('node:path');
const assert = require('node:assert/strict');
const ED = path.join(__dirname, '../..');
const { _electron: electron } = require(path.join(ED, 'node_modules/playwright'));
const { electronPath } = require(path.join(ED, 'scripts/electron-path.cjs'));
const { pid, all, field, shot, OUT } = require('./lib.cjs');
const valueCell = (page, name) => page.locator('#runtime-fields tbody tr').filter({ has: page.locator('td:first-child', { hasText: new RegExp(`^${name}$`) }) }).locator('td:last-child');
async function loadUntil(page, name) {
  for (let i = 0; i < 80; i++) {
    await page.waitForFunction(() => !document.querySelector('#runtime-field-status').textContent.startsWith('Loading'), null, { timeout: 5000 });
    if (await valueCell(page, name).count()) return;
    const more = page.getByRole('button', { name: 'Load more fields', exact: true });
    if (!(await more.isVisible()) || await more.isDisabled()) throw new Error(`${name} not found`);
    await more.click();
  }
}
(async () => {
  const p = await pid();
  // Wine PIDs repeat across prefixes: a duplicated PID is labelled with its prefix hash.
  const choice = new RegExp(`^Inspect process ${p.pid ?? p}( \\(prefix ${p.scope ? p.scope.slice(0, 8) : ""}\\))?$`);
  const app = await electron.launch({ executablePath: await electronPath(), args: [ED] });
  const page = await app.firstWindow();
  page.on('pageerror', e => console.log('renderer exception', String(e)));
  try {
    await page.waitForTimeout(3000);
    await page.getByRole('button', { name: 'Connect', exact: true }).click();
    await page.locator('#runtime-dialog[open]').waitFor();
    await page.getByRole('button', { name: choice }).click();
    await page.getByRole('button', { name: 'Runtime Explorer', exact: true }).click();
    await page.getByRole('button', { name: 'Globals', exact: true }).click();
    console.log('badge before:', await page.locator('#runtime-write-badge').innerText());
    await page.getByRole('button', { name: 'Enable writes…', exact: true }).click();
    await page.locator('#runtime-write-confirm').click();
    await page.waitForFunction(() => /Writes enabled/.test(document.querySelector('#runtime-write-badge').textContent), null, { timeout: 5000 });
    console.log('badge after:', await page.locator('#runtime-write-badge').innerText());
    await page.getByRole('button', { name: 'Refresh fields', exact: true }).click();
    await loadUntil(page, 'tierb_real');
    for (const [name, value] of [['tierb_real', '3.25'], ['tierb_i32', '-7'], ['tierb_i64', '-9007199254740993'], ['tierb_bool', 'false'], ['tierb_str', 'from the UI']]) {
      await loadUntil(page, name);
      await valueCell(page, name).dblclick();
      const input = page.getByRole('textbox', { name: `New value for ${name}`, exact: true });
      await input.fill(value); await input.press('Enter');
      await page.waitForFunction(n => new RegExp(`${n} = .*\\(read back\\)|${n}.*(refused|rejected|failed)`, 'i').test(document.querySelector('#runtime-write-status').textContent), name, { timeout: 5000 })
        .catch(() => {});
      console.log('status:', await page.locator('#runtime-write-status').innerText());
    }
    // Invalid input stays in the editor
    await valueCell(page, 'tierb_i32').dblclick();
    const bad = page.getByRole('textbox', { name: 'New value for tierb_i32', exact: true });
    await bad.fill('lots'); await bad.press('Enter');
    console.log('invalid input status:', await page.locator('#runtime-write-status').innerText(), '| input still open:', await bad.isVisible());
    await bad.press('Escape');
    console.log('GML obs after UI writes:', (await field(p, 'global', 'tierb_obs')).item.value);
    await page.getByRole('button', { name: 'Refresh fields', exact: true }).click();
    await loadUntil(page, 'tierb_str');
    console.log('refreshed tierb_str cell:', await valueCell(page, 'tierb_str').innerText());
    console.log('history:\n' + await page.locator('#runtime-history').innerText());
    // Undo all five
    await page.screenshot({ path: path.join(OUT, 'live-studio-history.png') });
    console.log('history box', JSON.stringify(await page.evaluate(() => { const h = document.querySelector('#runtime-history'), f = document.querySelector('.explorer-footer'); const r = e => { const b = e.getBoundingClientRect(); return [b.top, b.bottom, getComputedStyle(e).overflowY, e.scrollHeight, e.clientHeight]; }; return { history: r(h), footer: r(f), win: innerHeight }; })));
    for (const b of await page.getByRole('button', { name: /^Undo tierb_/ }).all()) { await b.click(); await page.waitForTimeout(300); }
    console.log('GML obs after Undo:', (await field(p, 'global', 'tierb_obs')).item.value);
    // Instance builtin through the UI: Kris x
    await page.getByRole('button', { name: 'Instances', exact: true }).click();
    const kris = (await all(p, { kind: 'instances' })).items.find(i => i.object === 'obj_mainchara').id;
    await page.getByRole('button', { name: `Inspect instance ${kris}`, exact: true }).click();
    await loadUntil(page, 'x');
    const x0 = await valueCell(page, 'x').innerText();
    await valueCell(page, 'x').dblclick();
    await page.getByRole('textbox', { name: 'New value for x', exact: true }).fill(String(Number(x0) + 80));
    await page.keyboard.press('Enter');
    await page.waitForTimeout(500);
    console.log('x status:', await page.locator('#runtime-write-status').innerText(), '| game x now', (await field(p, kris, 'x')).item.value);
    shot('live-ui-x');
    await page.screenshot({ path: path.join(OUT, 'live-studio-ui.png') });
    await page.getByRole('button', { name: `Undo x to ${x0}`, exact: true }).click();
    await page.waitForTimeout(400);
    console.log('after Undo x: game x', (await field(p, kris, 'x')).item.value);
    // Reconnect drops write access
    await page.getByRole('button', { name: 'Disconnect', exact: true }).click();
    await page.getByRole('button', { name: 'Connect', exact: true }).click();
    await page.locator('#runtime-dialog[open]').waitFor();
    await page.getByRole('button', { name: choice }).click();
    await page.waitForTimeout(500);
    console.log('badge after reconnect:', await page.locator('#runtime-write-badge').innerText(), '| editable cells:', await page.locator('#runtime-fields td.editable').count());
  } finally { await app.close(); }
})().catch(e => { console.error('ERR', e); process.exit(1); });
