'use strict';
const $ = selector => document.querySelector(selector);
const api = window.editorAPI;
function log(message, level = '') {
  const line = document.createElement('div');
  line.textContent = message;
  line.className = level;
  line.dataset.time = String(Date.now()); // wall-clock ms, for test probes and the tooltip
  line.title = new Date().toLocaleTimeString();
  $('#log').append(line);
  while ($('#log').children.length > 200) $('#log').firstChild.remove();
  $('#log').scrollTop = $('#log').scrollHeight;
  $('#status-message').textContent = message;
}
function report(error) { log(error.message || String(error), 'error'); }
$('#clear-output').onclick = () => $('#log').replaceChildren();
let project = null, active = null, opening = 0;
const documents = new Map();
const editor = ace.edit('code-editor');
editor.setOptions({fontSize:13, showPrintMargin:false, tabSize:4, useSoftTabs:true,
  enableBasicAutocompletion:true, enableLiveAutocompletion:true});
editor.session.setUseWorker(false);
let writesEnabled=false, lastRuntimeSample=null;
// Live replacements made through this connection: runner target -> {id, path}. One entry per
// target: applying a buffer again replaces the previous replacement instead of stacking on it.
// liveAuthorized: this connection holds a live-code session (nonce in the main process).
// liveApplyConfirmed: the user confirmed Apply live; decompiling alone never implies it.
let liveAuthorized=false, liveApplyConfirmed=false, liveHeartbeatBusy=false, liveHeartbeatOk=0;
const liveApplied=new Map();
const LIVE_LEASE_MS=5000; // LiveLeaseMilliseconds in editor/runtime/source/LiveCode.hpp
function liveForDoc(doc) { return doc ? [...liveApplied].filter(([,entry])=>entry.path===doc.path) : []; }
function syncLiveControls() {
  const eligible=!!(connectedRuntime && lastRuntimeSample?.capabilities?.liveCode && active?.session && (active.file.kind==='script'||active.file.kind==='object'));
  $('#apply').disabled=!eligible;
  $('#revert-live').disabled=!(connectedRuntime && liveForDoc(active).length);
}
function forgetLive() { liveAuthorized=false; liveApplyConfirmed=false; liveApplied.clear(); syncLiveControls(); }
function annotateLive(doc, line, message) {
  if(!doc?.session) return;
  doc.session.setAnnotations(line ? [{row:line-1, column:0, type:'error', text:message}] : []);
  if(line && active===doc) editor.gotoLine(line);
}
function runtimeWorkspaceMode() { return writesEnabled ? 'Runtime · writes enabled' : 'Runtime · read-only'; }
function renderRuntimeDetails(sample) {
  const details=$('#runtime-details'); details.replaceChildren();
  const fields=[['Process',sample.pid],['Room',sample.room],['Runner',({vm:'VM (bytecode)',yyc:'YYC (compiled)'})[sample.runnerType] || 'Unknown'],['Events',sample.events],['Sample age',`${sample.ageMs ?? '?'} ms`],['Mode',writesEnabled ? 'Writes enabled' : 'Read-only inspection']];
  // Wine PIDs repeat across prefixes: name the prefix (a hash, never its path) for relay entries.
  if(connectedRuntime?.scope) fields.splice(1,0,['Wine prefix',connectedRuntime.scope.slice(0,8)]);
  properties(details,fields);
  details.append(element('p',sample.capabilities.liveCode ? 'Live GML replacement is available after explicit authorization; assets are not supported.' : 'Live code replacement is unavailable on this runner; assets are not supported.','muted'));
}
function setWritesEnabled(enabled) {
  writesEnabled=enabled;
  if(!$('#runtime-explorer').hidden) $('#workspace-mode').textContent=runtimeWorkspaceMode();
  if(lastRuntimeSample) renderRuntimeDetails(lastRuntimeSample);
}
const runtimeExplorer=window.createRuntimeInspector(api,{onWriteStateChange:setWritesEnabled,onDecompile:name=>decompileLive(name)});
function showWorkspace(runtime) {
  $('#file-workspace').hidden=runtime; $('#runtime-explorer').hidden=!runtime;
  $('#workspace-mode').textContent=runtime ? runtimeWorkspaceMode() : 'Loose files';
  for(const [id,selected] of [['show-runtime',runtime],['show-files',!runtime]]) {
    $(`#${id}`).classList.toggle('active',selected);
    $(`#${id}`).setAttribute('aria-pressed',String(selected));
  }
  runtimeExplorer.setVisible(runtime);
  if(!runtime) editor.resize();
}
$('#show-files').onclick=()=>showWorkspace(false);
$('#show-runtime').onclick=()=>showWorkspace(true);
function element(tag, text, className) {
  const node = document.createElement(tag);
  if(text !== undefined) node.textContent = text;
  if(className) node.className = className;
  return node;
}
function shortName(file) { return file.object ? `${file.object} · ${file.event}` : file.name.replace(/^gml_GlobalScript_/,''); }
// Decompiled live VM code (ROADMAP 68) lives in transient buffers: path "live:<pid>:<entry>", never a
// workspace file. The label says it is generated from the running game's bytecode.
const LIVE_LABEL='Decompiled live VM code';
function tabName(doc) { return doc.transient ? `${doc.file.name.replace(/\.gml$/,'').replace(/^gml_(?:GlobalScript|Script)_/,'')} · live VM` : shortName(doc.file); }
function dirty(doc) { return !!doc.session && doc.session.getValue() !== doc.saved; }
// A decompiled buffer can be saved to a mod even unedited, until it has been saved somewhere.
function savable(doc) { return dirty(doc) || (!!doc.transient && !doc.live?.savedTo); }
function anyDirty() { return [...documents.values()].some(dirty); }
function syncState() {
  $('#save').disabled = !active?.session || !savable(active);
  $('#save-state').textContent = anyDirty() ? 'Unsaved changes' : 'No changes';
  document.title = `${anyDirty() ? '● ' : ''}${project?.name || 'Runner Studio'} — Runner Studio`;
  renderTabs();
  syncLiveControls();
}
function group(label,parent,open=true) {
  const node=element('details'); node.open=open;
  node.append(element('summary',label)); parent.append(node); return node;
}
function resourceButton(file,parent) {
  const button=element('button',undefined,`resource${active?.path === file.path ? ' selected' : ''}`);
  button.dataset.path=file.path; button.title=file.path;
  const glyph={object:'◇',script:'{}',patch:'±',sprite:'▧',origin:'⌖',sound:'♪'}[file.kind] || '·';
  button.append(element('span',glyph,'glyph'),document.createTextNode(file.object ? file.event : shortName(file)));
  if($('#scope').value==='*' && file.chapter!=='launcher') {
    const label=file.chapter==='all_chapters' ? 'shared' : file.chapter.replace(/^chapter(\d+)_windows$/,'ch$1');
    button.append(element('small',label,'scope-badge'));
  }
  button.onclick=()=>openFile(file.path).catch(report); parent.append(button);
}
function renderTree() {
  const tree=$('#tree'); tree.replaceChildren();
  const scope=$('#scope').value, query=$('#resource-filter').value.toLowerCase();
  const files=(project?.files || []).filter(file=>(scope==='*' || file.chapter===scope) && file.path.toLowerCase().includes(query));
  $('#resource-count').textContent=String(files.length);
  const objects=files.filter(file=>file.kind==='object' && file.object);
  if(objects.length) {
    const names=[...new Set(objects.map(file=>file.object))].sort();
    const node=group(`Objects (${names.length})`,tree);
    for(const name of names) {
      const objectNode=group(name,node,names.length<8 || active?.file.object===name);
      for(const file of objects.filter(file=>file.object===name)) resourceButton(file,objectNode);
    }
  }
  for(const [label,kinds] of [['Scripts',['script']],['Sprites',['sprite','origin']],['Sounds',['sound']],['Patches',['patch']]]) {
    const entries=files.filter(file=>kinds.includes(file.kind));
    if(!entries.length) continue;
    const node=group(`${label} (${entries.length})`,tree);
    for(const file of entries) resourceButton(file,node);
  }
  if(!files.length) tree.append(element('p','No supported loose resources in this scope.','muted inset'));
}
function renderTabs() {
  $('#tabs').replaceChildren();
  for(const doc of documents.values()) {
    const tab=element('div',undefined,`tab${active===doc ? ' active' : ''}`);
    const button=element('button',`${dirty(doc) ? '● ' : ''}${tabName(doc)}`);
    button.setAttribute('role','tab'); button.setAttribute('aria-selected',String(active===doc));
    button.title=doc.transient ? `${LIVE_LABEL}: ${doc.live.entry} (process ${doc.live.pid}; not a workspace file)` : doc.path; button.onclick=()=>activate(doc);
    if(doc.transient) tab.classList.add('transient');
    const close=element('button','×','close'); close.setAttribute('aria-label',`Close ${doc.file.name}`);
    close.onclick=()=>{
      if(dirty(doc) && !confirm(`Discard unsaved changes to ${doc.file.name}?`)) return;
      documents.delete(doc.path);
      if(active===doc) activate([...documents.values()].at(-1) || null);
      syncState();
    };
    tab.append(button,close); $('#tabs').append(tab);
  }
}
function properties(parent,items) {
  const list=element('dl',undefined,'properties');
  for(const [name,value] of items) {
    const row=element('div'); row.append(element('dt',name),element('dd',String(value ?? '—'))); list.append(row);
  }
  parent.append(list);
}
function inspect(doc) {
  const panel=$('#resource-inspector'); panel.replaceChildren();
  if(!doc) { panel.append(element('p','Select a resource to inspect its properties.','muted inset')); return; }
  const heading=element('div',undefined,'resource-title');
  heading.append(element('span',doc.file.kind.toUpperCase(),'kind-icon'),element('b',doc.file.object || doc.file.name)); panel.append(heading);
  if(doc.transient) {
    const l=doc.live;
    properties(panel,[['Source',l.known ? 'Source applied live by this editor (retained text)' : `${LIVE_LABEL} (generated, not original source)`],['Process',l.pid],['Code entry',l.entry],
      ['Bytecode',l.known ? '—' : `${l.bytes} bytes · xxh64 ${l.digest}`],['Live replacement',l.id ? `#${l.id}${l.owned ? ' (this editor session)' : ' (another plugin or session)'}` : 'none (game code)'],
      ['File',l.savedTo ? `Saved to ${l.savedTo}` : 'Not a workspace file. Save replaces the matching loose file of the open mod, or offers Save to mod.'],
      ['data.win folder',l.dataDir ?? 'unknown']]);
    if(!l.known) panel.append(element('p','Comments, formatting, macros, enum names and local names discarded by the compiler cannot be recovered. Apply live compiles this buffer in the game; Revert live restores the running code only.','muted inset'));
  } else
  properties(panel,[['Scope',doc.file.chapter==='launcher' ? 'Root / game' : doc.file.chapter],['Resource',doc.file.kind],['File',doc.path],['Apply','Live replacement available only with a compatible runner']]);
  if(doc.session) {
    panel.append(element('div','Outline','section-label'));
    const outline=element('div',undefined,'outline'); panel.append(outline);
    let found=0;
    doc.session.getValue().split('\n').forEach((line,index)=>{
      const match=line.match(/^\s*(?:function\s+([\w]+)|#region\s+(.+)|#macro\s+([\w]+))/);
      if(!match || found++>=150) return;
      const button=element('button',match[1] || match[2] || match[3]);
      button.onclick=()=>{ editor.gotoLine(index+1); editor.focus(); }; outline.append(button);
    });
    if(!found) outline.append(element('p','No function or region declarations.','muted inset'));
  }
}
function activate(doc) {
  showWorkspace(false);
  active=doc;
  $('#welcome').hidden=!!doc; $('#code-editor').hidden=!doc?.session;
  $('#asset-preview').hidden=!doc || !!doc.session;
  $('#event-strip').replaceChildren(); $('#event-strip').hidden=!doc?.file.object;
  $('#document-path').textContent=doc?.transient ? `${doc.live.known ? 'Applied live source' : LIVE_LABEL} · ${doc.live.entry} · process ${doc.live.pid} · not saved` : doc?.path || 'No resource selected';
  if(doc?.file.object) for(const file of project.files.filter(file=>file.object===doc.file.object && file.chapter===doc.file.chapter)) {
    const button=element('button',file.event,file.path===doc.path ? 'active' : '');
    button.onclick=()=>openFile(file.path).catch(report); $('#event-strip').append(button);
  }
  if(doc?.session) { editor.setSession(doc.session); editor.resize(); editor.focus(); }
  else if(doc) preview(doc);
  inspect(doc); syncState(); renderTree();
}
async function openFile(path,line) {
  const ticket=++opening;
  let doc=documents.get(path);
  if(!doc) {
    const file=project.files.find(file=>file.path===path);
    if(!file) throw new Error('Resource is no longer in the workspace.');
    const result=await api.read(path); doc={...result,path,file,saved:result.text};
    if(typeof result.text==='string') {
      doc.session=ace.createEditSession(result.text,/\.(diff|patch)$/.test(path) ? 'ace/mode/diff' : 'ace/mode/gml');
      doc.session.setUseWorker(false); doc.session.setTabSize(4);
      doc.session.on('change',()=>{ syncState(); if(active===doc) inspect(doc); });
    }
    documents.set(path,doc);
  }
  if(ticket!==opening) return;
  activate(doc); if(line && doc.session) editor.gotoLine(line);
}
function preview(doc) {
  const host=$('#asset-preview'); host.replaceChildren(); host.append(element('h2',doc.file.name));
  if(doc.file.kind==='sprite') {
    const stage=element('div',undefined,'preview-stage'), image=element('img');
    image.alt=doc.file.name;
    const controls=element('div',undefined,'preview-controls'), label=element('label','Zoom '), zoom=element('input'), info=element('span','Loading image…');
    zoom.type='range'; zoom.min='1'; zoom.max='12'; zoom.value='3'; zoom.setAttribute('aria-label','Sprite zoom');
    const resize=()=>{ image.width=image.naturalWidth*Number(zoom.value); image.height=image.naturalHeight*Number(zoom.value); };
    image.onload=()=>{ info.textContent=`${image.naturalWidth} × ${image.naturalHeight} px`; resize(); };
    image.onerror=()=>report(new Error('This PNG could not be decoded.'));
    image.src=doc.dataUrl;
    zoom.oninput=resize; label.append(zoom); controls.append(label,info); stage.append(image); host.append(controls,stage);
    host.append(element('p','Pixel preview. Edit the source PNG in your image editor; close and reopen this resource to refresh.','muted'));
  } else if(doc.file.kind==='sound') {
    const audio=element('audio'); audio.controls=true; audio.src=doc.dataUrl; audio.preload='metadata'; host.append(audio);
    host.append(element('p','Local preview only. Playback here does not trigger audio in the game.','muted'));
  }
}
// A transient (decompiled) buffer is saved over the matching loose file of the open mod, through
// the same revision-checked workspace save, after confirmation. Without one, Save to mod writes
// <mod>/<data.win folder>/code/<entry>.gml into a mod folder the user picks or creates (main
// process dialogs). It never touches data.win.
const saveEntry=doc=>/^gml_/.test(doc.live.entry) ? doc.live.entry : `gml_Script_${doc.live.entry}`;
function workspaceMatch(doc) {
  const want=new Set([doc.file.name.toLowerCase(),`${saveEntry(doc)}.gml`.toLowerCase()]);
  return (project?.files || []).filter(file=>file.kind===doc.file.kind && want.has(file.path.split('/').pop().toLowerCase()));
}
async function saveToMod(doc) {
  const text=doc.session.getValue(), result=await api.saveToMod(saveEntry(doc),doc.live.dataDir ?? null,text);
  if(!result) return;
  doc.saved=text; doc.live.savedTo=`${result.mod}/${result.path}`; syncState(); if(active===doc) inspect(doc);
  if(project?.root===result.root) { project.files=(await api.index()).files; renderTree(); }
  log(`Saved ${doc.live.known ? 'applied live source' : LIVE_LABEL.toLowerCase()} to ${doc.live.savedTo}${result.replaced ? ' (replaced the existing file)' : ''}. Not applied to the running game; the mod's loose GML loads on the next start.`,'success');
}
async function saveTransient(doc) {
  const matches=workspaceMatch(doc);
  if(!matches.length) return saveToMod(doc);
  if(matches.length>1) throw new Error(`Several loose files are named ${doc.file.name} (${matches.map(file=>file.path).join(', ')}); open the one to change and paste the code there.`);
  const target=matches[0];
  if(!confirm(`Replace the saved contents of ${target.path} with this ${doc.live.known ? 'applied live source' : 'decompiled live VM code'}? This only writes the loose file; the running game is not changed.`)) return;
  const text=doc.session.getValue(), current=await api.read(target.path);
  const result=await api.save(target.path,text,current.revision);
  const open=documents.get(target.path);
  if(open && !dirty(open)) { open.session.setValue(text); open.saved=text; }
  if(open) open.revision=result.revision;
  doc.saved=text; doc.live.savedTo=`${project.name}/${target.path}`; syncState(); if(active===doc) inspect(doc);
  log(`Saved ${LIVE_LABEL.toLowerCase()} buffer to ${target.path}. Not applied to the running game.`,'success');
}
async function save() {
  const doc=active;
  if(!doc?.session || !savable(doc)) return;
  if(doc.transient) { $('#save').disabled=true; try { await saveTransient(doc); } finally { syncState(); } return; }
  const text=doc.session.getValue(); $('#save').disabled=true;
  try {
    const result=await api.save(doc.path,text,doc.revision);
    doc.revision=result.revision; doc.saved=text; syncState();
    if(!anyDirty()) $('#save-state').textContent='Saved · requires reload';
    log(`Saved ${doc.path}. Not applied to the running game.`,'success');
  } catch(error) { syncState(); throw error; }
}
async function loadProject(value) {
  if(!value) return;
  project=value; documents.clear(); active=null;
  $('#project-name').textContent=value.name; $('#project-name').title=value.root;
  const scope=$('#scope'); scope.replaceChildren();
  const all=element('option','All resources'); all.value='*'; scope.append(all);
  for(const name of [...new Set(value.files.map(file=>file.chapter))].sort()) {
    const option=element('option',name==='launcher' ? 'Root / game' : name); option.value=name; scope.append(option);
  }
  for(const id of ['scope','quick-open','find']) $(`#${id}`).disabled=false;
  $('#resource-filter').value=''; activate(null);
  log(`Opened ${value.name}: ${value.files.length} loose resources.`,'success');
}
$('#open-mod').onclick=async()=>{
  if(anyDirty() && !confirm('Discard unsaved changes and open another mod?')) return;
  try { await loadProject(await api.choose()); } catch(error) { report(error); }
};
$('#save').onclick=()=>save().catch(report);
// While the game compiles a live apply its thread is busy, and on Linux the relay serves one
// connection at a time: snapshot polls in that window are skipped rather than read as a lost game.
let liveBusy=false, liveQuietUntil=0;
function setLiveBusy(busy) { liveBusy=busy; liveQuietUntil=busy ? Infinity : Date.now()+2000; }
async function revertLiveIds(runtime, ids) {
  const failed=[];
  for(const id of ids) {
    try { const result=await api.revertLiveCode(runtime,id); if(result.outcome!=='applied') failed.push(`${id}: ${result.error || 'refused'}`); }
    catch(error) { failed.push(`${id}: ${error.message || error}`); }
  }
  return failed;
}
// Apply live: compile the active buffer in the game and replace its target(s). Nothing is saved.
$('#apply').onclick=async()=>{
  if(liveBusy) return;
  const doc=active, runtime=connectedRuntime;
  setLiveBusy(true);
  try {
    if(!doc?.session || !runtime) throw new Error('Open a script or object event and connect to a compatible runner.');
    let plan;
    try { plan=RunnerLiveSource.prepare(doc.file, doc.session.getValue()); }
    catch(error) { const line=RunnerLiveSource.errorLine(error.message); annotateLive(doc,line,error.message); throw new Error(`Apply live: ${error.message}`); }
    if(doc.transient && doc.live.runtimeId!==runtimeId(runtime))
      throw new Error(`Apply live: this buffer was decompiled from process ${doc.live.pid}, not the connected process ${runtime.pid}. Decompile it again from this process.`);
    if(!liveApplyConfirmed) {
      if(!confirm('Apply this buffer to the running game? It is compiled in the game and replaces the running code only; nothing is saved to disk. Disconnecting reverts it.')) return;
      liveApplyConfirmed=true;
    }
    await ensureLiveSession(runtime);
    const applied=[];
    for(const {target,source} of plan.targets) {
      const result=await api.applyLiveCode(runtime,target,source);
      if(result.outcome==='applied') { applied.push({target,id:result.id}); continue; }
      // Undo the part of this batch that did apply; earlier replacements stay as they were.
      const failed=await revertLiveIds(runtime,applied.map(entry=>entry.id).reverse());
      if(failed.length) log(`Could not revert part of this apply (${failed.join('; ')}); disconnect to restore the original code.`,'error');
      const line=RunnerLiveSource.errorLine(result.error);
      annotateLive(doc,line,result.error || 'refused');
      if(result.outcome==='unknown') throw new Error(`Apply live ${target}: ${result.error}`);
      throw new Error(`Apply live ${target} failed${line ? ` (line ${line})` : ''}: ${result.error || 'refused'}`);
    }
    annotateLive(doc,0);
    // The new replacements run now; drop the ones they supersede.
    const superseded=applied.map(({target})=>liveApplied.get(target)?.id).filter(Boolean);
    // The applied text is retained so Decompile live code can offer it instead of generated code.
    for(const {target,id} of applied) liveApplied.set(target,{id,path:doc.path,file:doc.file,text:doc.session.getValue()});
    const failed=await revertLiveIds(runtime,superseded);
    if(failed.length) log(`Older live replacements could not be reverted (${failed.join('; ')}); they are reverted on disconnect.`,'error');
    log(`Applied live: ${applied.map(({target,id})=>`${target} (#${id})`).join(', ')}. Not saved to disk.`,'success');
  } catch(error) { report(error); }
  finally { setLiveBusy(false); syncLiveControls(); }
};
$('#revert-live').onclick=async()=>{
  if(liveBusy) return;
  const runtime=connectedRuntime, entries=liveForDoc(active);
  if(!runtime || !entries.length) return;
  setLiveBusy(true);
  try {
    const failed=[];
    for(const [target,{id}] of entries) {
      const result=await api.revertLiveCode(runtime,id).catch(error=>({outcome:'unknown',error:error.message||String(error)}));
      if(result.outcome==='applied') liveApplied.delete(target); else failed.push(`${target}: ${result.error || 'refused'}`);
    }
    if(failed.length) throw new Error(`Revert live failed for ${failed.join('; ')}`);
    log(`Reverted live: ${entries.map(([target])=>target).join(', ')}.`,'success');
  } catch(error) { report(error); }
  finally { setLiveBusy(false); syncLiveControls(); }
};
async function ensureLiveSession(runtime) {
  if(liveAuthorized) return;
  await api.authorizeLiveCode(runtime); liveAuthorized=true; liveHeartbeatOk=Date.now();
}
// What Apply live needs to know about a decompiled buffer: an object event is its whole body; a
// script file (gml_GlobalScript_*) declares functions; a script entry or a live script body is a
// pre-2.3 style body named after the script.
function liveFile(entry, body) {
  if(/^gml_Object_/.test(entry)) return {kind:'object',name:`${entry}.gml`};
  if(/^gml_GlobalScript_/.test(entry) && !body) return {kind:'script',name:`${entry}.gml`};
  return {kind:'script',name:`${entry.replace(/^gml_(?:Script|GlobalScript)_/,'')}.gml`};
}
function openTransient(runtime, live, text) {
  const path=`live:${runtimeId(runtime)}:${live.entry}`, existing=documents.get(path);
  if(existing && dirty(existing) && !confirm(`Replace your unsaved edits in the open ${LIVE_LABEL.toLowerCase()} buffer for ${live.entry}?`)) return false;
  const doc={path,file:liveFile(live.entry,live.body),transient:true,saved:text,live:{...live,pid:runtime.pid,runtimeId:runtimeId(runtime)}};
  doc.session=ace.createEditSession(text,'ace/mode/gml'); doc.session.setUseWorker(false); doc.session.setTabSize(4);
  doc.session.on('change',()=>{ syncState(); if(active===doc) inspect(doc); });
  documents.set(path,doc); activate(doc);
  return true;
}
const scriptTarget=name=>/^gml_/.test(name) ? name : `gml_Script_${name}`;
// Decompile live code (ROADMAP 68): the running VM's current bytecode for one script or code entry,
// decompiled in the game. A failure leaves every open buffer as it was.
let decompileBusy=false;
async function decompileLive(name) {
  if(decompileBusy || liveBusy) return;
  const runtime=connectedRuntime, sample=lastRuntimeSample;
  try {
    if(!runtime || !sample) throw new Error('Connect to a runtime first.');
    if(sample.runnerType!=='vm') throw new Error(sample.runnerType==='yyc' ? 'Decompile live code is VM-only: this game is YYC (compiled native code has no bytecode).' : 'Decompile live code needs the VM runner.');
    if(!sample.capabilities?.liveCode) throw new Error('Decompile live code needs the in-game compiler, which is unavailable on this runner.');
    const target=scriptTarget(name), known=liveApplied.get(target);
    if(known?.text && confirm(`Runner Studio applied ${target} live (#${known.id}) in this session. Open the source you applied instead of decompiling the running bytecode?`)) {
      const entry=known.file?.name ? known.file.name.replace(/\.gml$/,'') : target;
      if(openTransient(runtime,{entry,target,known:true,id:known.id,owned:true,body:false,bytes:0,digest:''},known.text)) log(`Opened the source applied live to ${target} (#${known.id}).`,'success');
      return;
    }
    if(!liveAuthorized && !confirm('Decompile live code reads the running game\'s VM bytecode over the live-code channel and decompiles it in the game. Nothing in the game is changed. Enable the live-code session for this connection?')) return;
    decompileBusy=true; setLiveBusy(true);
    await ensureLiveSession(runtime);
    const result=await api.decompileLiveCode(runtime,target);
    if(runtime!==connectedRuntime) throw new Error('The connection changed while decompiling; nothing was opened.');
    if(result.outcome!=='applied') throw new Error(`Decompile live code ${target}: ${result.error || 'refused'}`);
    const live={entry:result.entry || target,target,dataDir:result.dataDir ?? null,known:false,id:result.id,owned:result.owned,body:result.body,bytes:result.bytes,digest:result.digest};
    if(openTransient(runtime,live,result.source))
      log(`${LIVE_LABEL}: ${live.entry} (${result.bytes} bytes${result.id ? `, live replacement #${result.id}` : ''}). Generated from bytecode; not original source and not saved.`,'success');
  } catch(error) { report(error); }
  finally { if(decompileBusy) { decompileBusy=false; setLiveBusy(false); } }
}
$('#scope').onchange=renderTree; $('#resource-filter').oninput=renderTree;
function showOutput(results) {
  $('#log').hidden=results; $('#results').hidden=!results;
  $('#show-output').classList.toggle('active',!results); $('#show-results').classList.toggle('active',results);
}
$('#show-output').onclick=()=>showOutput(false); $('#show-results').onclick=()=>showOutput(true);
$('#find').onclick=()=>{ $('#search-dialog').showModal(); $('#search-input').focus(); };
$('#cancel-search').onclick=()=>$('#search-dialog').close();
$('#search-form').onsubmit=async event=>{
  event.preventDefault();
  try {
    const matches=await api.search($('#search-input').value); $('#results').replaceChildren();
    for(const match of matches) {
      const button=element('button',`${match.path}:${match.line}  ${match.text}`);
      button.onclick=()=>openFile(match.path,match.line).catch(report); $('#results').append(button);
    }
    if(!matches.length) $('#results').append(element('p','No matches in saved files.'));
    $('#match-count').textContent=String(matches.length); showOutput(true); $('#search-dialog').close();
  } catch(error) { report(error); }
};
function updatePicker() {
  const query=$('#picker-input').value.toLowerCase(); $('#picker-results').replaceChildren();
  for(const file of (project?.files || []).filter(file=>file.path.toLowerCase().includes(query)).slice(0,100)) {
    const button=element('button',shortName(file)); button.append(element('small',file.path));
    button.onclick=()=>{ $('#picker').close(); openFile(file.path).catch(report); }; $('#picker-results').append(button);
  }
}
$('#quick-open').onclick=()=>{ $('#picker-input').value=''; updatePicker(); $('#picker').showModal(); $('#picker-input').focus(); };
$('#picker-input').oninput=updatePicker;
$('#picker-input').onkeydown=event=>{ if(event.key==='Enter') { event.preventDefault(); $('#picker-results button')?.click(); } };
editor.commands.addCommand({name:'saveLooseFile',bindKey:{win:'Ctrl-S',mac:'Command-S'},exec:()=>save().catch(report)});
editor.completers=[{getCompletions(_editor,session,_pos,prefix,callback) {
  const names=new Set(['if','else','var','function','return','switch','case','break','with','global','self','other','true','false','undefined']);
  for(const file of project?.files || []) names.add(file.object || file.name.replace(/^gml_GlobalScript_/,'').replace(/\.(gml|png|ogg|wav)$/,''));
  for(const name of session.getValue().match(/\b[a-zA-Z_]\w*\b/g) || []) names.add(name);
  callback(null,[...names].filter(name=>name.startsWith(prefix)).slice(0,150).map(name=>({caption:name,value:name,meta:'workspace',score:100})));
}}];
editor.selection.on('changeCursor',()=>{ const cursor=editor.getCursorPosition(); $('#cursor').textContent=`Ln ${cursor.row+1}, Col ${cursor.column+1}`; });
window.addEventListener('keydown',event=>{
  if(!(event.ctrlKey || event.metaKey)) return;
  if(event.key.toLowerCase()==='p' && project) { event.preventDefault(); $('#quick-open').click(); }
  if(event.key.toLowerCase()==='f' && event.shiftKey && project) { event.preventDefault(); $('#find').click(); }
  if(event.key.toLowerCase()==='s') { event.preventDefault(); save().catch(report); }
});
window.addEventListener('beforeunload',event=>{ if(anyDirty()) { event.preventDefault(); event.returnValue=false; } });
new ResizeObserver(()=>editor.resize()).observe($('#document-area'));
api.initial().then(loadProject).catch(report);
let connectedPid=null, connectedRuntime=null, polling=false, runtimeSession=0, connectionAttempt=0;
// Automatic reconnection. A lost sample (process exit, stall, or a GameMaker game_change such as
// DELTARUNE's chapter switch, which starts a new process and leaves the old one stalled until the
// new one runs) does not end the session: the editor keeps retrying the same process and watches
// for a bridge that was not present when the user connected. Exactly one such new bridge is
// adopted; several are never guessed between. Discovery is not game identification, so this only
// follows processes that appeared after the user's explicit connection.
const RECONNECT_MS=180000;
let knownPids=new Set(), reconnect=null;
const runtimeId=runtime=>`${runtime.pid}:${runtime.scope ?? ''}`;
function attach(runtime, sample, known) {
  const pid=runtime.pid;
  ++runtimeSession; reconnect=null;
  runtimeExplorer.disconnect();
  connectedPid=pid; connectedRuntime=runtime; knownPids=new Set([...known].filter(other=>other!==runtimeId(runtime)));
  renderSnapshot(sample);
  $('#connect').textContent='Disconnect';
}
function startReconnect(runtime, error) {
  if(liveAuthorized) api.releaseLiveCode(runtime).catch(()=>{});
  if(liveApplied.size) log('Connection lost: live replacements are reverted by the game (release or lease expiry) and are not re-applied.','error');
  forgetLive();
  const pid=runtime.pid;
  ++runtimeSession;
  connectedPid=null; connectedRuntime=null; lastRuntimeSample=null;
  reconnect={lostRuntime:runtime, lostPid:pid, since:performance.now(), reason:error.message || String(error)};
  runtimeExplorer.disconnect(`Process ${pid} stopped responding; reconnecting`);
  $('#connect').textContent='Disconnect';
  $('#runtime-status').textContent='Reconnecting…';
  $('.runtime').classList.remove('connected');
  $('#runtime-details').replaceChildren(element('p',`Lost process ${pid} (${reconnect.reason}). Waiting for it to resume or for the game's next process (chapter change or restart)…`,'muted'));
  log(`Runtime process ${pid} lost: ${reconnect.reason}. Reconnecting automatically…`,'error');
}
async function reconnectTick() {
  const state=reconnect, session=runtimeSession;
  const live=()=>reconnect===state && session===runtimeSession;
  const elapsed=performance.now()-state.since;
  if(elapsed>RECONNECT_MS) {
    disconnect(`Process ${state.lostPid} was lost and no new runtime answered within ${RECONNECT_MS/1000} s. Connect manually.`);
    log('Automatic reconnection gave up.','error'); return;
  }
  const adopt=(runtime,sample,known)=>{
    attach(runtime,sample,known);
    const pid=runtime.pid;
    const took=(performance.now()-state.since)/1000;
    log(`Reconnected read-only to process ${pid} after ${took.toFixed(1)} s${runtimeId(runtime)===runtimeId(state.lostRuntime) ? '' : ` (was process ${state.lostPid})`}.`,'success');
  };
  // The lost process and the discovery are asked together: a lost process that never answers
  // costs a full request deadline, which would otherwise delay every look for its successor.
  const [resumed,runtimes]=await Promise.all([
    api.snapshot(state.lostRuntime).catch(()=>null), // null: still lost
    api.discover().catch(()=>[]),
  ]);
  if(!live()) return;
  if(resumed) { adopt(state.lostRuntime,resumed,knownPids); return; }
  const fresh=runtimes.filter(runtime=>runtimeId(runtime)!==runtimeId(state.lostRuntime) && !knownPids.has(runtimeId(runtime)));
  if(fresh.length>1) {
    $('#runtime-details').replaceChildren(element('p',`Lost process ${state.lostPid}. Several new runtimes appeared (${fresh.map(runtime=>runtime.pid).join(', ')}); choose one with Connect.`,'muted'));
    return;
  }
  if(!fresh.length) return;
  try {
    const sample=await api.snapshot(fresh[0]); // fails while the new process is still starting
    if(live()) adopt(fresh[0],sample,new Set([...knownPids,runtimeId(state.lostRuntime),...runtimes.map(runtimeId)]));
  } catch { /* not ready yet */ }
}
function disconnect(reason='Disconnected') {
  if(connectedRuntime && liveAuthorized) {
    const count=liveApplied.size;
    api.releaseLiveCode(connectedRuntime).then(()=>{ if(count) log(`Reverted ${count} live replacement(s) on disconnect.`,'success'); },
      error=>log(`Live revert on disconnect could not be confirmed: ${error.message||error}. The game reverts it when the lease expires.`,'error'));
  }
  forgetLive();
  ++runtimeSession; ++connectionAttempt;
  connectedPid=null; connectedRuntime=null; lastRuntimeSample=null; reconnect=null;
  runtimeExplorer.disconnect(reason);
  $('#connect').textContent='Connect';
  $('#runtime-status').textContent='Disconnected';
  $('.runtime').classList.remove('connected');
  $('#runtime-details').replaceChildren(element('p',reason,'muted'));
}
function renderSnapshot(sample) {
  lastRuntimeSample=sample;
  runtimeExplorer.snapshot(sample,connectedRuntime);
  renderRuntimeDetails(sample);
  $('#runtime-status').textContent='Connected';
  $('.runtime').classList.add('connected');
  syncLiveControls();
}
async function refreshRuntimes() {
  const list=$('#runtime-list'); list.replaceChildren(element('p','Looking for local bridges…','muted'));
  try {
    const runtimes=await api.discover(); list.replaceChildren();
    const duplicatePids=new Set(runtimes.filter(runtime=>runtimes.filter(other=>other.pid===runtime.pid).length>1).map(runtime=>runtime.pid));
    for(const runtime of runtimes) {
      const label=`Inspect process ${runtime.pid}${duplicatePids.has(runtime.pid) ? (runtime.scope ? ` (prefix ${runtime.scope.slice(0,8)})` : ' (legacy entry)') : ''}`;
      const button=element('button',label);
      button.onclick=async()=>{
        const attempt=++connectionAttempt;
        try {
          const sample=await api.snapshot(runtime);
          if(attempt!==connectionAttempt || !$('#runtime-dialog').open) return;
          attach(runtime,sample,runtimes.map(runtimeId));
          $('#runtime-dialog').close();
          log(`Connected read-only to process ${runtime.pid}.`,'success');
        } catch(error) { if(attempt===connectionAttempt) report(error); }
      };
      list.append(button);
    }
    if(!runtimes.length) list.append(element('p','No RunnerEditor bridges found. The game must have the compatible bridge plugin loaded.','muted'));
  } catch(error) { list.replaceChildren(element('p',error.message,'muted')); report(error); }
}
$('#connect').onclick=()=>{
  if(connectedPid!==null || reconnect) { disconnect(); log('Runtime disconnected.'); return; }
  $('#runtime-dialog').showModal(); refreshRuntimes();
};
$('#runtime-dialog').addEventListener('close',()=>{ ++connectionAttempt; });
$('#refresh-runtimes').onclick=refreshRuntimes;
setInterval(async()=>{
  if(polling || (connectedPid===null && !reconnect) || liveBusy) return;
  polling=true;
  try {
    if(reconnect) { await reconnectTick(); return; }
    const runtime=connectedRuntime, session=runtimeSession;
    try { const sample=await api.snapshot(runtime); if(session===runtimeSession && runtime===connectedRuntime) renderSnapshot(sample); }
    catch(error) { if(session===runtimeSession && runtime===connectedRuntime && Date.now()>=liveQuietUntil) startReconnect(runtime,error); }
  } finally { polling=false; }
},1000);
// A lease on the runner expires after five seconds. This heartbeat makes a renderer crash or
// dropped relay connection restore the original code without trusting a reconnect to re-apply it.
setInterval(async()=>{
  if(liveHeartbeatBusy || !liveAuthorized || !liveApplied.size || !connectedRuntime) return;
  const runtime=connectedRuntime; liveHeartbeatBusy=true;
  try {
    const result=await api.heartbeatLiveCode(runtime);
    if(result.code==='session') throw new Error(result.error || 'session ended');
    if(result.outcome==='applied') liveHeartbeatOk=Date.now();
    else if(Date.now()-liveHeartbeatOk>=LIVE_LEASE_MS) throw new Error(result.error || 'not renewed');
  } catch(error) {
    // A single slow reply is tolerated; once a whole lease passes without renewal the game has
    // reverted on its own, so the editor forgets the replacements too.
    if(runtime===connectedRuntime && (/session/i.test(error.message||'') || Date.now()-liveHeartbeatOk>=LIVE_LEASE_MS)) {
      forgetLive(); report(new Error(`Live replacement lease lost (${error.message||error}); the game restored the original code.`));
    }
  } finally { liveHeartbeatBusy=false; }
},1000);
