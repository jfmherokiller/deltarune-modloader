const { app, BrowserWindow, ipcMain, dialog, Menu, session } = require('electron');
const path = require('node:path');
const { pathToFileURL } = require('node:url');

let window;
let workspace;
const documentUrl = pathToFileURL(path.join(__dirname, 'ui', 'index.html')).href;
const argument = process.argv.find(value => value.startsWith('--workspace='));

function handle(name, handler) {
  ipcMain.handle(name, (event, ...args) => {
    if (event.sender !== window.webContents || event.senderFrame?.url !== documentUrl)
      throw new Error('Untrusted caller');
    return handler(...args);
  });
}
function current() {
  if (!workspace) throw new Error('Open a loose-mod folder first.');
  return workspace;
}
async function open(root) {
  const { Workspace } = require('./lib/workspace.cjs');
  // Linux installs routinely reach the game through symlinks (~/.steam/steam, library
  // mounts). Resolve the folder the user picked once; links inside it stay rejected.
  if (process.platform !== 'win32') root = await require('node:fs/promises').realpath(root);
  const candidate = new Workspace(root);
  const index = await candidate.index();
  workspace = candidate;
  return index;
}

function runtimeKey(runtime) {
  // Write sessions are per registry entry: a Wine PID alone is ambiguous across prefixes.
  // A bare PID (resolved only while unique) and a legacy unscoped entry get distinct keys.
  if (Number.isInteger(runtime) && runtime > 0 && runtime <= 0xffffffff) return `${runtime}:pid`;
  if (!runtime || typeof runtime !== 'object' || Array.isArray(runtime) || !Number.isInteger(runtime.pid) || runtime.pid < 1 || runtime.pid > 0xffffffff ||
      !(runtime.scope === undefined || runtime.scope === null || (typeof runtime.scope === 'string' && /^[0-9a-f]{32}$/.test(runtime.scope)))) throw new TypeError('Invalid runtime reference');
  if (runtime.scope === undefined) return `${runtime.pid}:pid`; // Windows entry: the PID is system-wide
  return `${runtime.pid}:${runtime.scope ?? 'legacy'}`;
}

app.whenReady().then(async () => {
  Menu.setApplicationMenu(null);
  session.defaultSession.setPermissionRequestHandler((_contents, _permission, callback) => callback(false));
  session.defaultSession.setPermissionCheckHandler(() => false);
  window = new BrowserWindow({
    width: 1460, height: 940, minWidth: 1000, minHeight: 680,
    backgroundColor: '#25272b', title: 'Runner Studio — Runtime Editor',
    webPreferences: { preload: path.join(__dirname, 'preload.cjs'), contextIsolation: true,
      nodeIntegration: false, sandbox: true, webSecurity: true }
  });
  window.webContents.setWindowOpenHandler(() => ({ action: 'deny' }));
  window.webContents.on('will-navigate', event => event.preventDefault());
  // Unsaved buffers: people get a native prompt; automated runs (see lib/close-guard.cjs) close.
  const closeGuard = require('./lib/close-guard.cjs');
  const automatedDiscard = closeGuard.automatedDiscard(app.commandLine);
  if (automatedDiscard) console.log('Runner Studio: automated run, unsaved changes are discarded on close');
  window.webContents.on('will-prevent-unload', event => {
    const discard = closeGuard.discardOnUnload(automatedDiscard, () => dialog.showMessageBoxSync(window, {
      type: 'warning', buttons: ['Keep editing', 'Discard and close'], defaultId: closeGuard.KEEP, cancelId: closeGuard.KEEP,
      title: 'Unsaved loose files', message: 'Close without saving your changes?'
    }));
    if (discard) event.preventDefault(); // preventDefault on will-prevent-unload lets the unload proceed
  });
  handle('workspace:initial', () => argument ? open(argument.slice('--workspace='.length)) : null);
  handle('workspace:choose', async () => {
    const result = await dialog.showOpenDialog(window, { title: 'Open loose-mod folder', properties: ['openDirectory'] });
    return result.canceled ? null : open(result.filePaths[0]);
  });
  handle('workspace:index', () => current().index());
  handle('workspace:read', relative => current().read(relative));
  handle('workspace:save', (relative, text, revision) => current().save(relative, text, revision));
  // Save to mod (decompiled live buffers): the user picks or creates the mod folder and the data.win
  // folder inside it here, in the main process; the renderer only names the code entry.
  let lastModsDir = null;
  handle('workspace:saveToMod', async (entry, dataDir, text) => {
    const saveToMod = require('./lib/save-to-mod.cjs');
    const file = saveToMod.fileName(entry), choices = saveToMod.folderChoices(dataDir);
    const picked = await dialog.showOpenDialog(window, {
      title: `Save ${file} to mod: choose or create the mod folder`, buttonLabel: 'Use this mod folder',
      defaultPath: workspace ? path.dirname(workspace.root) : lastModsDir || undefined,
      properties: ['openDirectory', 'createDirectory', 'promptToCreate']
    });
    if (picked.canceled || !picked.filePaths[0]) return null;
    let root = picked.filePaths[0];
    await require('node:fs/promises').mkdir(root, { recursive: true });
    if (process.platform !== 'win32') root = await require('node:fs/promises').realpath(root);
    lastModsDir = path.dirname(root);
    let choice = choices[0];
    if (choices.length > 1) {
      const answer = await dialog.showMessageBox(window, {
        type: 'question', title: 'Save to mod', message: `Which data.win should ${path.basename(root)} change with ${file}?`,
        detail: choices.map(c => `${c.label}: ${c.relative(file)}`).join('\n'),
        buttons: [...choices.map(c => c.label), 'Cancel'], defaultId: 0, cancelId: choices.length
      });
      if (answer.response >= choices.length) return null;
      choice = choices[answer.response];
    }
    const relative = choice.relative(file);
    const result = await saveToMod.saveToMod(root, relative, text, async existing => (await dialog.showMessageBox(window, {
      type: 'warning', title: 'Save to mod', message: `${existing} already exists in ${path.basename(root)}. Replace it?`,
      buttons: ['Replace', 'Cancel'], defaultId: 1, cancelId: 1
    })).response === 0);
    return result && { ...result, root, mod: path.basename(root) };
  });
  handle('workspace:search', query => current().search(query));
  handle('runtime:discover', () => require('./lib/runtime.cjs').discover());
  handle('runtime:snapshot', runtime => require('./lib/runtime.cjs').snapshot(runtime));
  handle('runtime:inspect', (runtime, query) => require('./lib/runtime.cjs').inspect(runtime, query));
  // Tier B scalar writes. The renderer asks after the user confirms the warning dialog; the
  // nonce stays in this process, and a write without a session for that PID is refused here
  // before anything reaches the game. Sessions are per connection: never restored on reconnect.
  const writeSessions = new Map(); // prefix-qualified runtime -> nonce
  handle('runtime:authorizeWrites', async runtime => {
    const key = runtimeKey(runtime);
    const result = await require('./lib/runtime.cjs').session(runtime);
    if (!result.writeScalars || !result.nonce) throw new Error(result.error || 'This runtime does not accept scalar writes');
    writeSessions.set(key, result.nonce);
    return { runnerType: result.runnerType, writeScalars: result.writeScalars, writeBuiltins: result.writeBuiltins };
  });
  handle('runtime:revokeWrites', runtime => { writeSessions.delete(runtimeKey(runtime)); return true; });
  handle('runtime:write', async (runtime, field) => {
    const key = runtimeKey(runtime);
    const nonce = writeSessions.get(key);
    if (!nonce) throw new Error('Writes are not enabled for this process. Enable writes first.');
    const result = await require('./lib/runtime.cjs').writeScalar(runtime, nonce, field);
    if (result.code === 'session') writeSessions.delete(key); // the process restarted or the PID was reused
    return result;
  });
  const liveSessions = new Map();
  handle('runtime:authorizeLiveCode', async runtime => {
    const key=runtimeKey(runtime), result=await require('./lib/runtime.cjs').liveSession(runtime);
    if(!result.liveCode || !result.nonce) throw new Error(result.error || 'This runner cannot apply live code');
    liveSessions.set(key,result.nonce); return {runnerType:result.runnerType};
  });
  handle('runtime:applyLiveCode', async (runtime,target,source) => {
    const nonce=liveSessions.get(runtimeKey(runtime)); if(!nonce) throw new Error('Live code is not enabled for this process.');
    return require('./lib/runtime.cjs').liveApply(runtime,nonce,require('node:crypto').randomUUID(),target,source);
  });
  handle('runtime:revertLiveCode', async (runtime,id) => {
    const nonce=liveSessions.get(runtimeKey(runtime)); if(!nonce) throw new Error('Live code is not enabled for this process.');
    return require('./lib/runtime.cjs').liveRevert(runtime,nonce,require('node:crypto').randomUUID(),id);
  });
  // Read-only, but on the same authorized live channel (the Enable live code session).
  handle('runtime:decompileLiveCode', async (runtime,target) => {
    const key=runtimeKey(runtime), nonce=liveSessions.get(key); if(!nonce) throw new Error('Live code is not enabled for this process.');
    const result=await require('./lib/runtime.cjs').liveDecompile(runtime,nonce,require('node:crypto').randomUUID(),target);
    if(result.code === 'session') liveSessions.delete(key);
    return result;
  });
  handle('runtime:heartbeatLiveCode', async runtime => {
    const key=runtimeKey(runtime), nonce=liveSessions.get(key); if(!nonce) throw new Error('Live code is not enabled for this process.');
    const result=await require('./lib/runtime.cjs').liveHeartbeat(runtime,nonce,require('node:crypto').randomUUID());
    if(result.code === 'session') liveSessions.delete(key);
    return result;
  });
  handle('runtime:releaseLiveCode', async runtime => {
    const key=runtimeKey(runtime), nonce=liveSessions.get(key); liveSessions.delete(key);
    if(!nonce) return true; await require('./lib/runtime.cjs').liveRelease(runtime,nonce,require('node:crypto').randomUUID()); return true;
  });
  await window.loadURL(documentUrl);
  if (process.env.RUNNER_STUDIO_SMOKE_EXIT === '1') {
    console.log('Runner Studio smoke: window loaded');
    app.quit();
  }
});
app.on('window-all-closed', () => app.quit());
