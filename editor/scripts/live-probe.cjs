'use strict';
// live-probe.cjs - drive the real Runner Studio UI against a running game and log what it sees.
//
// For in-game tests (docs/testing/ingame-test-session.md). Launches the editor through Playwright,
// connects to a discovered RunnerEditor bridge exactly as a user would (Connect -> Inspect process),
// opens the Runtime Explorer and then, every --interval ms, records the runtime status, process,
// room and recent output lines as JSON lines. In every process+room it is connected to (after the
// room has been stable for 1 s) it performs a live read: it pages through the globals until
// --global is loaded and records its value, retrying when a room change interrupted the read.
// The probe never reconnects by itself; reconnection is the editor's job.
//
//   node scripts/live-probe.cjs --out probe.jsonl [--global chapter] [--pid N] [--stop-file F]
//
// Stops (and closes the editor) when the stop file exists or on SIGINT/SIGTERM. The editor is
// launched for automation (scripts/studio-automation.cjs): closing never waits for an
// unsaved-changes prompt, and a close that does not finish within 10 s kills the editor.
const fs = require('node:fs');
const { launchStudio, closeStudio } = require('./studio-automation.cjs');

const args = {};
for (let i = 2; i < process.argv.length; i++) {
  const key = /^--(.+)$/.exec(process.argv[i])?.[1];
  if (!key) throw new Error(`Unexpected argument ${process.argv[i]}`);
  args[key] = process.argv[i + 1] && !process.argv[i + 1].startsWith('--') ? process.argv[++i] : true;
}
const out = args.out || 'live-probe.jsonl';
const stopFile = args['stop-file'] || `${out}.stop`;
const globalName = args.global || 'chapter';
const interval = Number(args.interval || 250);
const started = Date.now();
const write = record => fs.appendFileSync(out, JSON.stringify({ t: Date.now(), s: +((Date.now() - started) / 1000).toFixed(2), ...record }) + '\n');
let stopping = false;
for (const signal of ['SIGINT', 'SIGTERM']) process.on(signal, () => { stopping = true; });

async function readGlobal(page) {
  // A live action through the inspector pipe: load pages until the named global appears.
  await page.getByRole('button', { name: 'Runtime Explorer', exact: true }).click();
  await page.getByRole('button', { name: 'Globals', exact: true }).click();
  await page.getByRole('searchbox', { name: 'Filter loaded fields', exact: true }).fill('');
  const t0 = Date.now();
  await page.getByRole('button', { name: 'Refresh fields', exact: true }).click();
  for (let pages = 0; pages < 64; pages++) {
    await page.waitForFunction(() => !document.querySelector('#runtime-field-status').textContent.startsWith('Loading'), null, { timeout: 5000 });
    const found = await page.evaluate(name => [...document.querySelectorAll('#runtime-fields tbody tr')]
      .map(row => [...row.cells].map(cell => cell.textContent)).find(cells => cells[0] === name), globalName);
    const status = await page.locator('#runtime-field-status').innerText();
    if (found) return { global: globalName, type: found[1], value: found[3], pages: pages + 1, ms: Date.now() - t0, status };
    const more = page.getByRole('button', { name: 'Load more fields', exact: true });
    if (!(await more.isVisible()) || await more.isDisabled()) return { global: globalName, missing: true, pages: pages + 1, ms: Date.now() - t0, status };
    await more.click();
  }
  return { global: globalName, missing: true, ms: Date.now() - t0 };
}

(async () => {
  fs.rmSync(stopFile, { force: true });
  // Default profile (profile: false), as before; only the close behaviour is automated.
  const { app, page } = await launchStudio({ profile: false });
  page.on('console', message => { if (message.type() === 'error') write({ event: 'renderer-error', text: message.text() }); });
  page.on('pageerror', error => write({ event: 'renderer-exception', text: String(error) }));
  write({ event: 'editor-started' });
  try { await probe(page); }
  finally {
    await page.screenshot({ path: `${out}.png` }).catch(() => {});
    write({ event: 'editor-closing' });
    await closeStudio(app);
    write({ event: 'editor-closed' });
  }
})().catch(error => { write({ event: 'probe-error', error: error.stack || String(error) }); process.exit(1); });

async function probe(page) {
  await page.waitForLoadState('load');
  await page.waitForFunction(() => document.querySelector('#log')?.textContent.includes('Runner Studio ready'));
  await page.locator('#connect').click();
  await page.waitForFunction(() => document.querySelector('#runtime-dialog').open);
  let target = null;
  while (!target && !stopping) {
    await page.locator('#refresh-runtimes').click();
    await page.waitForTimeout(1000);
    const names = await page.locator('#runtime-list button').allInnerTexts();
    target = names.find(name => args.pid ? name === `Inspect process ${args.pid}` : /^Inspect process \d+$/.test(name));
  }
  if (target) {
    write({ event: 'manual-connect', button: target });
    await page.getByRole('button', { name: target, exact: true }).click();
  }
  // readKey = the process+room last read successfully. A read is (re)tried once the room has
  // been stable for 1 s, so a read cut short by a room change (which clears the explorer) is
  // repeated in the next room instead of being reported as the result for that process.
  let last = '', lastLog = 0, readKey = null, keySince = 0;
  while (!stopping && !fs.existsSync(stopFile)) {
    const state = await page.evaluate(() => ({
      status: document.querySelector('#runtime-status').textContent,
      visibility: document.visibilityState,
      context: document.querySelector('#runtime-context').textContent,
      details: document.querySelector('#runtime-details').innerText.replace(/\s+/g, ' ').slice(0, 300),
      log: [...document.querySelectorAll('#log div')].map(line => ({ text: line.textContent, level: line.className, at: Number(line.dataset.time) || undefined })),
    }));
    for (const line of state.log.slice(lastLog)) write({ event: 'editor-log', ...line });
    lastLog = state.log.length;
    const key = `${state.status}|${state.context}`;
    if (key !== last) { write({ event: 'state', status: state.status, context: state.context, visibility: state.visibility, details: state.details }); last = key; keySince = Date.now(); }
    const pid = /^Process (\d+)/.exec(state.context)?.[1];
    if (state.status === 'Connected' && pid && key !== readKey && Date.now() - keySince >= 1000) {
      let result;
      try { result = await readGlobal(page); }
      catch (error) { result = { failed: error.message }; }
      const now = await page.evaluate(() => `${document.querySelector('#runtime-status').textContent}|${document.querySelector('#runtime-context').textContent}`);
      const interrupted = now !== key;
      write({ event: result.failed ? 'live-read-failed' : 'live-read', pid: Number(pid), context: state.context, interrupted, ...result });
      if (!interrupted && !result.failed) readKey = key;
    }
    await page.waitForTimeout(interval);
  }
}
