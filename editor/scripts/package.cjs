'use strict';
// Stage a portable Runner Studio build from the installed Electron runtime.
//
//   node scripts/package.cjs --out <dir> [--runtime-dll <RunnerEditor.dll>]
//
// The output contains Electron, the application under resources/app, only the runtime
// dependency used by the UI (ace-builds/src-noconflict), and optionally the game-side
// RunnerEditor.dll under runtime/. It packages for the current OS: run it on Windows for the
// Windows release and on Linux for the Linux CI artifact.
const fs = require('node:fs');
const path = require('node:path');
const { electronPath } = require('./electron-path.cjs');

const root = path.join(__dirname, '..');
const args = {};
for (let i = 2; i < process.argv.length; i++) {
  const key = /^--(.+)$/.exec(process.argv[i])?.[1];
  if (!key || !process.argv[i + 1]) throw new Error(`usage: node scripts/package.cjs --out <dir> [--runtime-dll <dll>]`);
  args[key] = process.argv[++i];
}
if (!args.out) throw new Error('--out is required');

function copy(from, to) {
  fs.mkdirSync(path.dirname(to), { recursive: true });
  fs.cpSync(from, to, { recursive: true, dereference: true, errorOnExist: false, force: true });
}

async function main() {
  const out = path.resolve(args.out);
  const binary = await electronPath();
  const electronDir = process.platform === 'darwin' ? path.resolve(binary, '../../..') : path.dirname(binary);
  fs.rmSync(out, { recursive: true, force: true });
  copy(electronDir, out);
  const appDir = path.join(out, process.platform === 'darwin' ? 'Electron.app/Contents/Resources/app' : 'resources/app');
  fs.rmSync(path.join(path.dirname(appDir), 'default_app.asar'), { force: true });

  const pkg = JSON.parse(fs.readFileSync(path.join(root, 'package.json'), 'utf8'));
  delete pkg.devDependencies;
  pkg.scripts = { start: 'electron .' };
  fs.mkdirSync(appDir, { recursive: true });
  fs.writeFileSync(path.join(appDir, 'package.json'), JSON.stringify(pkg, null, 2) + '\n');
  for (const item of ['main.cjs', 'preload.cjs', 'lib', 'ui', 'README.md'])
    copy(path.join(root, item), path.join(appDir, item));
  const ace = path.dirname(require.resolve('ace-builds/package.json', { paths: [root] }));
  copy(path.join(ace, 'src-noconflict'), path.join(appDir, 'node_modules/ace-builds/src-noconflict'));
  copy(path.join(ace, 'package.json'), path.join(appDir, 'node_modules/ace-builds/package.json'));
  for (const license of ['LICENSE', 'LICENSE.txt']) {
    const file = path.join(ace, license);
    if (fs.existsSync(file)) copy(file, path.join(appDir, 'node_modules/ace-builds', license));
  }

  const exe = process.platform === 'win32' ? 'electron.exe' : process.platform === 'darwin' ? null : 'electron';
  if (exe) {
    const studio = process.platform === 'win32' ? 'RunnerStudio.exe' : 'RunnerStudio';
    fs.renameSync(path.join(out, exe), path.join(out, studio));
  }
  if (args['runtime-dll']) {
    const dll = path.resolve(args['runtime-dll']);
    if (!fs.existsSync(dll)) throw new Error(`missing runtime DLL: ${dll}`);
    copy(dll, path.join(out, 'runtime/RunnerEditor.dll'));
    copy(path.join(root, 'runtime/README.md'), path.join(out, 'runtime/README.md'));
  }
  fs.writeFileSync(path.join(out, 'RUNNER_STUDIO.txt'),
    `Runner Studio ${pkg.version}\n\nStart ${process.platform === 'win32' ? 'RunnerStudio.exe' : './RunnerStudio'}.\n` +
    `The optional game-side bridge is runtime/RunnerEditor.dll; install it as described in runtime/README.md.\n`);
  console.log(`Packaged Runner Studio in ${out}`);
}

main().catch(error => { console.error(error.stack || String(error)); process.exit(1); });
