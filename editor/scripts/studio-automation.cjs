'use strict';
// Launch and close Runner Studio for automated runs: UI tests (tests/*.e2e.cjs), the live probe
// and the live drivers in tests/live/. Nothing here needs a person at the keyboard.
//
// - Every launch passes --test-discard-unsaved-on-close (lib/close-guard.cjs), so closing with a
//   dirty editor buffer drops it instead of showing the native "Keep editing / Discard and close"
//   prompt, which Playwright cannot answer.
// - closeStudio() is bounded: if the app has not exited after CLOSE_TIMEOUT_MS it is killed and
//   the close throws, so a hang becomes a test failure instead of a stuck run.
// - A temporary --user-data-dir profile is removed after close, even when the close failed.
// - Renderer confirm()/alert() prompts never block: Playwright dismisses page dialogs that have
//   no handler (confirm() returns false). Tests that need "OK" register page.once('dialog', ...).
const fs = require('node:fs/promises');
const os = require('node:os');
const path = require('node:path');
const { _electron: electron } = require('playwright');
const { electronPath } = require('./electron-path.cjs');
const { TEST_DISCARD_SWITCH } = require('../lib/close-guard.cjs');

const APP = path.join(__dirname, '..');
const CLOSE_TIMEOUT_MS = 10000;
const delay = ms => new Promise(resolve => { const t = setTimeout(resolve, ms); t.unref?.(); });

async function closeStudio(app, timeout = CLOSE_TIMEOUT_MS) {
  const child = app.process();
  const exited = () => child.exitCode !== null || child.signalCode !== null;
  const closed = app.close().then(() => 'closed', error => { if (exited()) return 'closed'; throw error; });
  const outcome = await Promise.race([closed, delay(timeout).then(() => 'timeout')]);
  if (outcome === 'closed') return;
  child.kill('SIGKILL');
  await Promise.race([closed.catch(() => {}), delay(5000)]);
  throw new Error(`Runner Studio did not exit within ${timeout} ms of close (blocked by a dialog?); it was killed`);
}

// options.args: extra Electron arguments (e.g. --workspace=DIR).
// options.profile: prefix for a temporary --user-data-dir, or false to use the default profile.
// options.discardOnClose: false launches like a person would (unsaved changes prompt); tests of
//   that path must stub dialog.showMessageBoxSync in the main process before closing.
async function launchStudio({ args = [], profile = 'runner-studio-ui-', discardOnClose = true } = {}) {
  const dir = profile ? await fs.mkdtemp(path.join(process.env.TMPDIR || os.tmpdir(), profile)) : null;
  const cleanup = () => dir ? fs.rm(dir, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 }) : undefined;
  let app;
  try {
    app = await electron.launch({ executablePath: await electronPath(),
      args: [APP, ...(discardOnClose ? [TEST_DISCARD_SWITCH] : []), ...(dir ? [`--user-data-dir=${dir}`] : []), ...args] });
    const page = await app.firstWindow();
    await page.waitForLoadState('load'); // buttons exist before studio.js wires them
    let closing;
    const close = () => closing ??= (async () => { try { await closeStudio(app); } finally { await cleanup(); } })();
    return { app, page, profile: dir, close };
  } catch (error) {
    if (app) await closeStudio(app).catch(() => {});
    await cleanup();
    throw error;
  }
}

// Run every cleanup step (falsy entries are skipped) even when an earlier one throws, then
// rethrow the first failure: a failed close must not leave fixtures listening.
async function settle(...steps) {
  let failure = null;
  for (const step of steps) {
    if (!step) continue;
    try { await step(); } catch (error) { failure ??= error; }
  }
  if (failure) throw failure;
}

module.exports = { launchStudio, closeStudio, settle, CLOSE_TIMEOUT_MS };
