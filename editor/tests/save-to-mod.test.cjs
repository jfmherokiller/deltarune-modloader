'use strict';
// Save to mod (decompiled live buffers): target paths and create-or-replace (SYNTHETIC files only).
const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs/promises');
const path = require('node:path');
const os = require('node:os');
const { fileName, folderChoices, saveToMod } = require('../lib/save-to-mod.cjs');

test('Save to mod paths follow the loose-mod layout of the data.win folder', () => {
  assert.equal(fileName('gml_GlobalScript_scr_x'), 'gml_GlobalScript_scr_x.gml');
  for (const bad of ['scr_x', 'gml_../x', '', 'gml_a b', null]) assert.throws(() => fileName(bad), /code entry/, String(bad));
  const paths = dataDir => folderChoices(dataDir).map(c => c.relative('gml_Script_x.gml'));
  assert.deepEqual(paths('chapter5_windows'), ['chapter5_windows/code/gml_Script_x.gml', 'all_chapters/code/gml_Script_x.gml']);
  assert.deepEqual(paths('.'), ['code/gml_Script_x.gml']);
  assert.deepEqual(paths('game'), ['game/code/gml_Script_x.gml']);
  assert.deepEqual(paths(null), ['all_chapters/code/gml_Script_x.gml', 'code/gml_Script_x.gml']);
  for (const bad of ['../x', '/abs', 'C:/x', 7]) assert.throws(() => folderChoices(bad), /data.win folder/, String(bad));
});

test('Save to mod creates the file, and replaces an existing one only when confirmed', async t => {
  const root = await fs.mkdtemp(path.join(await fs.realpath(process.env.TMPDIR || os.tmpdir()), 'save-to-mod-'));
  t.after(() => fs.rm(root, { recursive: true, force: true }));
  const relative = 'chapter5_windows/code/gml_GlobalScript_scr_x.gml', asked = [];
  const created = await saveToMod(root, relative, 'a = 1;\n', async () => { asked.push('create'); return true; });
  assert.equal(created.replaced, false); assert.deepEqual(asked, []);
  assert.equal(await fs.readFile(path.join(root, relative), 'utf8'), 'a = 1;\n');
  assert.equal(await saveToMod(root, relative, 'a = 2;\n', async p => { asked.push(p); return false; }), null);
  assert.equal(await fs.readFile(path.join(root, relative), 'utf8'), 'a = 1;\n');
  const replaced = await saveToMod(root, relative, 'a = 3;\n', async p => { asked.push(p); return true; });
  assert.equal(replaced.replaced, true); assert.deepEqual(asked, [relative, relative]);
  assert.equal(await fs.readFile(path.join(root, relative), 'utf8'), 'a = 3;\n');
});
