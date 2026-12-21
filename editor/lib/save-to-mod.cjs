'use strict';
// Save to mod: where a decompiled live buffer goes when the open mod has no matching loose file.
// The main process asks for the mod folder (a native picker that can create one) and the data.win
// folder inside it; this module turns the answers into a loose-file path and writes it through
// Workspace (create, or the revision-checked save after the user confirms a replacement).
// Loose-mod layout (LooseMods): mods\<Mod>\<data.win folder>\code\<code entry>.gml, "." being the
// game folder itself (mods\<Mod>\code), and all_chapters for every chapterN_windows data.win.
const { Workspace } = require('./workspace.cjs');

const CODE_ENTRY = /^gml_[A-Za-z0-9_@]{1,196}$/;
const { DATA_DIR } = require('./runtime.cjs');   // the decompile reply's dataDir grammar

function fileName(entry) {
  if (typeof entry !== 'string' || !CODE_ENTRY.test(entry)) throw new Error('Save to mod needs a gml_* code entry name');
  return `${entry}.gml`;
}

// The data.win folders offered for a process whose data.win folder is dataDir (null = unknown),
// most specific first.
function folderChoices(dataDir) {
  if (dataDir !== null && dataDir !== undefined && (typeof dataDir !== 'string' || !DATA_DIR.test(dataDir))) throw new Error('Invalid data.win folder');
  const label = dir => dir === '.' ? 'Mod root (game folder data.win)' : dir;
  const dirs = dataDir == null ? ['all_chapters', '.'] : /^chapter\d+_windows$/i.test(dataDir) ? [dataDir, 'all_chapters'] : [dataDir];
  return dirs.map(dir => ({ dir, label: label(dir), relative: entryFile => dir === '.' ? `code/${entryFile}` : `${dir}/code/${entryFile}` }));
}

// Writes text to root/relative. confirmReplace(relative) decides about an existing file.
// Returns { path, revision, replaced } or null when the user kept the existing file.
async function saveToMod(root, relative, text, confirmReplace) {
  const workspace = new Workspace(root);
  try { return { ...(await workspace.create(relative, text)), replaced: false }; }
  catch (error) {
    if (error.code !== 'EXISTS') throw error;
    if (!(await confirmReplace(relative))) return null;
    const current = await workspace.read(relative);
    return { ...(await workspace.save(relative, text, current.revision)), replaced: true };
  }
}

module.exports = { fileName, folderChoices, saveToMod };
