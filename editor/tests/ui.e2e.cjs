const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs/promises');
const os = require('node:os');
const path = require('node:path');
const net = require('node:net');
const { listenChannel, WINDOWS } = require('./transport-fixture.cjs');
// Native Electron for this OS, a temporary profile, bounded close and no unsaved-changes prompt.
const { launchStudio, settle, CLOSE_TIMEOUT_MS } = require('../scripts/studio-automation.cjs');

// Both endpoints are synthetic fixtures; no game is installed or launched.
async function syntheticInspector(pid = process.pid, scope) { // scope: a Wine prefix (relay registry) identity
  const state = { room:'SYNTHETIC_fixture_room', revision:1, error:null, delay:0, capability:true, liveCode:false, commands:[], liveCommands:[], sockets:new Set(), held:null, globalCount:66, pageSize:{globals:64,instances:64,instance:64} };
  const field = (name,type,value,source='dynamic') => ({name,type,value,source,readOnly:true});
  const globals = () => [
    field('fixture_revision','int32',String(state.revision)),
    field('exact_integer','int64','9223372036854775807'),
    field('<img src=x onerror=alert(1)>','string','<script>window.fixtureInjected = true</script>'),
    ...Array.from({length:state.globalCount-3},(_,i)=>field(`global_${String(i).padStart(2,'0')}`,'real',String(i)))
  ];
  const telemetry = net.createServer(socket => socket.end(JSON.stringify({
    protocol:1,pid,room:state.room,events:12,ageMs:0,sampledAt:Date.now(),runnerType:'unknown',
    scripts:[{name:'gml_Script_fixture_hot',calls:state.revision,address:0},{name:'gml_Script_fixture_cold',calls:1,address:4660}],
    capabilities:{inspect:true,inspectVariables:state.capability,liveCode:state.liveCode,liveAssets:false}
  })+'\n'));
  const inspector = net.createServer(socket => {
    state.sockets.add(socket); socket.on('close',()=>state.sockets.delete(socket)); socket.on('error',()=>{});
    let request='';
    socket.on('data',chunk=>{
      request+=chunk.toString('ascii');
      if(!request.includes('\n')) return;
      // Exact ASCII grammar, no JSON requests or telemetry on this endpoint.
      assert.match(request,/^(?:globals [0-9]+|instances [0-9]+|instance [0-9]+ [0-9]+)\n$/);
      state.commands.push(request);
      const parts=request.trim().split(' '), kind=parts[0];
      const target=kind==='instance' ? Number(parts[1]) : null, offset=Number(parts.at(-1));
      const all=kind==='globals' ? globals() : kind==='instances' ? [
        {id:100001,object:'obj_fixture_player'}, {id:100002,object:'obj_fixture_enemy'}
      ] : [field('id','int32',String(target),'builtin'),field('x','real',target===100001 ? '12.5' : '42','builtin'),
        field('visible','bool','true','builtin'),field('label','string',`instance-${target}`),field('large','int64','9223372036854775807')];
      const size=state.pageSize[kind];
      const result={protocol:2,pid,kind,target,offset,items:state.error!==null ? [] : all.slice(offset,offset+size),
        hasMore:state.error===null && all.length>offset+size,room:state.error!==null ? null : state.room,ageMs:0,sampledAt:Date.now(),error:state.error};
      const reply=()=>{ if(!socket.destroyed) { result.sampledAt=Date.now(); socket.end(JSON.stringify(result)+'\n'); } };
      if(state.held?.command===request) { const hold=state.held; state.held=null; hold.release=reply; hold.resolve(); }
      else if(state.delay) setTimeout(reply,state.delay); else reply();
    });
  });
  const live = net.createServer(socket => {
    socket.on('error',()=>{});
    let line=''; socket.on('data', bytes => {
      line += bytes.toString('utf8'); if(!line.includes('\n')) return;
      const [op, nonce, request] = line.trim().split(' '); state.liveCommands.push(line);
      const base={protocol:4,pid,op,request:request ?? null,id:op==='apply'?17:0,liveCode:state.liveCode,runnerType:'vm',outcome:'applied',duplicate:false,error:null};
      socket.end(JSON.stringify(op==='session' ? {...base,request:null,nonce:'a'.repeat(32)} : base)+'\n');
    });
  });
  const stop=server=>new Promise(resolve=>server.listening ? server.close(resolve) : resolve());
  await listenChannel(telemetry,'snapshot',pid,scope);
  try { await listenChannel(inspector,'inspect',pid,scope); await listenChannel(live,'live',pid,scope); } catch(error) { await stop(telemetry); await stop(inspector); throw error; }
  return {pid,state,stopTelemetry:()=>stop(telemetry),holdNext(command) {
    const hold={command,release:null}; hold.received=new Promise(resolve=>{hold.resolve=resolve;}); state.held=hold; return hold;
  },async close() {
    for(const socket of state.sockets) socket.destroy();
    await Promise.all([stop(telemetry),stop(inspector),stop(live)]);
  }};
}
async function launchFixture(args=[],options={}) {
  const ui=await launchStudio({args,profile:'runner-inspector-ui-',...options});
  ui.page.setDefaultTimeout(6000);
  return ui;
}
async function connectFixture(page,pid) {
  await page.getByRole('button',{name:'Connect',exact:true}).click();
  const choice=page.getByRole('button',{name:`Inspect process ${pid}`,exact:true});
  await choice.waitFor({timeout:15000});
  await choice.click();
  await page.waitForFunction(()=>document.querySelector('#runtime-status').textContent==='Connected');
}

test('Runtime Explorer reads paged typed globals without a mod and never interprets values as HTML', {timeout:30000}, async()=>{
  const fixture=await syntheticInspector(); let ui;
  try {
    ui=await launchFixture(); const {page}=ui;
    await page.getByRole('button',{name:'Runtime Explorer',exact:true}).click();
    assert.match(await page.locator('#runtime-explorer').innerText(),/Connect to a runtime/);
    await connectFixture(page,fixture.pid);
    await page.locator('#runtime-fields tbody tr').first().waitFor();
    assert.equal(await page.locator('#runtime-fields tbody tr').count(),64);
    assert.match(await page.locator('#runtime-fields').innerText(),/9223372036854775807/);
    assert.match(await page.locator('#runtime-fields').innerText(),/<script>window.fixtureInjected = true<\/script>/);
    assert.equal(await page.locator('#runtime-fields img, #runtime-fields script').count(),0);
    assert.equal(await page.evaluate(()=>window.fixtureInjected),undefined);
    assert.match(await page.locator('#runtime-limits').innerText(),/64/);
    await page.getByRole('button',{name:'Load more fields',exact:true}).click();
    await page.waitForFunction(()=>document.querySelectorAll('#runtime-fields tbody tr').length===66);
    assert.ok(fixture.state.commands.includes('globals 64\n'));
    await page.getByRole('searchbox',{name:'Filter loaded fields',exact:true}).fill('exact_integer');
    assert.equal(await page.locator('#runtime-fields tbody tr').count(),1);
    await page.getByRole('searchbox',{name:'Filter loaded fields',exact:true}).fill('');
    fixture.state.revision=2;
    await page.getByRole('button',{name:'Refresh fields',exact:true}).click();
    await page.waitForFunction(()=>document.querySelector('#runtime-fields tbody tr td:last-child')?.textContent==='2');
    assert.equal(await page.locator('#runtime-fields tbody tr').count(),64);
    assert.equal(await page.getByRole('button',{name:'Apply live',exact:true}).isDisabled(),true);
    assert.match(await page.locator('#runtime-sample-age').innerText(),/ago|ms|seconds/);
  } finally {await settle(ui?.close,fixture.close);}
});

test('Script panel filters and sorts GmScriptHooks call-count snapshots', {timeout:30000}, async()=>{
  const fixture=await syntheticInspector(); let ui;
  try {
    ui=await launchFixture(); const {page}=ui;
    await page.getByRole('button',{name:'Runtime Explorer',exact:true}).click();
    await connectFixture(page,fixture.pid);
    await page.getByRole('button',{name:'Scripts',exact:true}).click();
    await page.getByRole('cell',{name:'gml_Script_fixture_hot',exact:true}).waitFor();
    assert.equal(await page.locator('#runtime-scripts tbody tr').count(),2);
    assert.match(await page.locator('table#runtime-scripts').innerText(),/0x1234/);
    await page.getByRole('searchbox',{name:'Filter scripts',exact:true}).fill('cold');
    assert.equal(await page.locator('#runtime-scripts tbody tr').count(),1);
    await page.getByRole('searchbox',{name:'Filter scripts',exact:true}).fill('');
    await page.getByRole('button',{name:'Name',exact:true}).click();
    assert.equal(await page.locator('#runtime-scripts tbody tr td').first().innerText(),'gml_Script_fixture_cold');
  } finally {await settle(ui?.close,fixture.close);}
});

test('instance groups page independently and late target responses never repaint another selection', {timeout:30000}, async()=>{
  const fixture=await syntheticInspector(); fixture.state.pageSize.instances=1; fixture.state.pageSize.instance=3; let ui;
  try {
    ui=await launchFixture(); const {page}=ui;
    await connectFixture(page,fixture.pid);
    await page.getByRole('button',{name:'Runtime Explorer',exact:true}).click();
    await page.getByRole('button',{name:'Instances',exact:true}).click();
    await page.getByRole('button',{name:'Inspect instance 100001',exact:true}).waitFor();
    assert.match(await page.locator('#runtime-object-groups').innerText(),/obj_fixture_player/);
    await page.getByRole('button',{name:'Load more instances',exact:true}).click();
    await page.getByRole('button',{name:'Inspect instance 100002',exact:true}).waitFor();
    assert.ok(fixture.state.commands.includes('instances 1\n'));
    await page.getByRole('button',{name:'Inspect instance 100001',exact:true}).click();
    await page.waitForFunction(()=>document.querySelectorAll('#runtime-fields tbody tr').length===3);
    assert.match(await page.locator('#runtime-fields').innerText(),/builtin/);
    assert.match(await page.locator('#runtime-fields').innerText(),/12.5/);
    const delayed=fixture.holdNext('instance 100001 3\n');
    await page.getByRole('button',{name:'Load more fields',exact:true}).click(); await delayed.received;
    await page.getByRole('button',{name:'Inspect instance 100002',exact:true}).click();
    await page.waitForFunction(()=>document.querySelector('#runtime-fields tbody tr td:last-child')?.textContent==='100002');
    delayed.release(); await page.waitForTimeout(150); // Allow the older real IPC response to settle.
    assert.equal(await page.locator('#runtime-fields tbody tr').count(),3);
    assert.doesNotMatch(await page.locator('#runtime-fields').innerText(),/instance-100001|12.5/);
    await page.getByRole('button',{name:'Load more fields',exact:true}).click();
    await page.waitForFunction(()=>document.querySelectorAll('#runtime-fields tbody tr').length===5);
    assert.match(await page.locator('#runtime-fields').innerText(),/instance-100002/);
    assert.match(await page.locator('#runtime-fields').innerText(),/9223372036854775807/);
    assert.ok(fixture.state.commands.includes('instance 100002 3\n'));
    await page.getByRole('searchbox',{name:'Filter loaded instances',exact:true}).fill('enemy');
    assert.equal(await page.locator('#runtime-object-groups button').count(),1);
    const commands=fixture.state.commands.length;
    await page.waitForTimeout(1250); // Cross the telemetry poll interval; inspection must remain manual.
    assert.equal(fixture.state.commands.length,commands);
    await page.getByRole('button',{name:'Refresh instances',exact:true}).click();
    await page.waitForFunction(()=>document.querySelector('#runtime-instance-status').textContent.includes('1 loaded'));
    assert.equal(await page.locator('#runtime-fields tbody tr').count(),0);
    assert.equal(await page.getByRole('button',{name:'Refresh fields',exact:true}).isDisabled(),true);
  } finally {await settle(ui?.close,fixture.close);}
});

test('failed pages and room changes clear values, and same-PID reconnect invalidates pending requests', {timeout:40000}, async()=>{
  const fixture=await syntheticInspector(); let ui;
  try {
    ui=await launchFixture(); const {page}=ui;
    await page.getByRole('button',{name:'Runtime Explorer',exact:true}).click();
    await connectFixture(page,fixture.pid);
    await page.locator('#runtime-fields tbody tr').first().waitFor();
    fixture.state.error='SYNTHETIC inspection failed';
    await page.getByRole('button',{name:'Load more fields',exact:true}).click();
    await page.waitForFunction(()=>document.querySelector('#runtime-field-status').textContent.includes('Request failed'));
    assert.equal(await page.locator('#runtime-fields tbody tr').count(),0);
    assert.equal(await page.locator('#runtime-more-fields').isVisible(),false);
    assert.equal(await page.locator('#runtime-sample-age').innerText(),'No variable sample');
    fixture.state.error=''; // The protocol distinguishes even an empty error string from null.
    await page.getByRole('button',{name:'Refresh fields',exact:true}).click();
    await page.waitForFunction(()=>!document.querySelector('#runtime-refresh-fields').disabled);
    assert.match(await page.locator('#runtime-field-status').innerText(),/Request failed/);
    fixture.state.error=null;
    await page.getByRole('button',{name:'Refresh fields',exact:true}).click();
    await page.locator('#runtime-fields tbody tr').first().waitFor();
    fixture.state.room='SYNTHETIC_next_room';
    await page.waitForFunction(()=>document.querySelector('#runtime-context').textContent.includes('SYNTHETIC_next_room'));
    assert.equal(await page.locator('#runtime-fields tbody tr').count(),0);
    assert.match(await page.locator('#runtime-notice').innerText(),/changed/);
    await page.getByRole('button',{name:'Refresh fields',exact:true}).click();
    await page.locator('#runtime-fields tbody tr').first().waitFor();
    const delayed=fixture.holdNext('globals 64\n');
    await page.getByRole('button',{name:'Load more fields',exact:true}).click(); await delayed.received;
    await page.getByRole('button',{name:'Disconnect',exact:true}).click();
    assert.equal(await page.locator('#runtime-fields tbody tr').count(),0);
    fixture.state.revision=7;
    await connectFixture(page,fixture.pid);
    await page.waitForFunction(()=>document.querySelector('#runtime-fields tbody tr td:last-child')?.textContent==='7');
    delayed.release(); await page.waitForTimeout(150);
    assert.equal(await page.locator('#runtime-fields tbody tr').count(),64);
    assert.equal(await page.locator('#runtime-fields tbody tr td:last-child').first().innerText(),'7');
    await fixture.stopTelemetry();
    await page.waitForFunction(()=>document.querySelector('#runtime-status').textContent==='Reconnecting…');
    assert.equal(await page.locator('#runtime-fields tbody tr').count(),0);
    assert.equal(await page.locator('#runtime-object-groups button').count(),0);
    assert.equal(await page.locator('#runtime-sample-age').innerText(),'No variable sample');
  } finally {await settle(ui?.close,fixture.close);}
});

test('a lost runtime is followed to the one new process (chapter change) but never to a pre-existing one', {timeout:60000}, async()=>{
  // SYNTHETIC: three fake processes. `bystander` exists before connecting, `next` appears later.
  const first=await syntheticInspector(), bystander=await syntheticInspector(process.pid+400000);
  bystander.state.room='SYNTHETIC_bystander_room';
  let next, ui;
  try {
    ui=await launchFixture(); const {page}=ui;
    await connectFixture(page,first.pid);
    await page.getByRole('button',{name:'Runtime Explorer',exact:true}).click();
    await page.locator('#runtime-fields tbody tr').first().waitFor();
    await first.stopTelemetry();
    await page.waitForFunction(()=>document.querySelector('#runtime-status').textContent==='Reconnecting…');
    assert.equal(await page.locator('#runtime-fields tbody tr').count(),0);
    assert.equal(await page.getByRole('button',{name:'Disconnect',exact:true}).isVisible(),true);
    await page.waitForTimeout(2500); // the bystander must not be adopted
    assert.equal(await page.locator('#runtime-status').innerText(),'Reconnecting…');
    next=await syntheticInspector(process.pid+800000); next.state.room='SYNTHETIC_next_chapter'; next.state.revision=9;
    await page.waitForFunction(()=>document.querySelector('#runtime-status').textContent==='Connected',null,{timeout:8000});
    assert.match(await page.locator('#runtime-context').innerText(),new RegExp(`Process ${next.pid} · Room SYNTHETIC_next_chapter`));
    assert.match(await page.locator('#log').innerText(),new RegExp(`Reconnected read-only to process ${next.pid} after [0-9.]+ s \\(was process ${first.pid}\\)`));
    // Live reads work again without user action: the explorer reloads globals from the new process.
    await page.waitForFunction(()=>document.querySelector('#runtime-fields tbody tr td:last-child')?.textContent==='9');
    // Losing that one and getting the same PID back resumes it.
    await next.stopTelemetry();
    await page.waitForFunction(()=>document.querySelector('#runtime-status').textContent==='Reconnecting…');
    await next.close(); next=await syntheticInspector(process.pid+800000); next.state.room='SYNTHETIC_resumed';
    await page.waitForFunction(()=>document.querySelector('#runtime-context').textContent.includes('SYNTHETIC_resumed'),null,{timeout:8000});
    assert.match(await page.locator('#log').innerText(),new RegExp(`Reconnected read-only to process ${next.pid} after [0-9.]+ s\\.`));
    // Disconnect while reconnecting stops the attempt.
    await next.stopTelemetry();
    await page.waitForFunction(()=>document.querySelector('#runtime-status').textContent==='Reconnecting…');
    await page.getByRole('button',{name:'Disconnect',exact:true}).click();
    assert.equal(await page.locator('#runtime-status').innerText(),'Disconnected');
    await next.close(); next=await syntheticInspector(process.pid+800000);
    await page.waitForTimeout(2500);
    assert.equal(await page.locator('#runtime-status').innerText(),'Disconnected');
  } finally { await settle(ui?.close, first.close, bystander.close, next?.close); }
});

test('the same Wine PID in two prefixes lists two choices and connects to the chosen one', {timeout:60000, skip:WINDOWS}, async()=>{
  // SYNTHETIC: two relay registry entries for one Wine PID, as two games in separate prefixes.
  const pid=process.pid+1200000, alphaScope='a'.repeat(32), betaScope='b'.repeat(32);
  const alpha=await syntheticInspector(pid,alphaScope), beta=await syntheticInspector(pid,betaScope);
  alpha.state.room='SYNTHETIC_prefix_alpha'; beta.state.room='SYNTHETIC_prefix_beta'; beta.state.revision=7;
  let ui;
  try {
    ui=await launchFixture(); const {page}=ui;
    await page.getByRole('button',{name:'Connect',exact:true}).click();
    const choice=page.getByRole('button',{name:`Inspect process ${pid} (prefix bbbbbbbb)`,exact:true});
    await choice.waitFor({timeout:15000});
    assert.equal(await page.getByRole('button',{name:`Inspect process ${pid} (prefix aaaaaaaa)`,exact:true}).count(),1);
    assert.equal(await page.getByRole('button',{name:`Inspect process ${pid}`,exact:true}).count(),0);
    await choice.click();
    await page.waitForFunction(()=>document.querySelector('#runtime-status').textContent==='Connected');
    assert.match(await page.locator('#runtime-details').innerText(),/Wine prefix\s+bbbbbbbb/);
    assert.match(await page.locator('#runtime-details').innerText(),/SYNTHETIC_prefix_beta/);
    await page.getByRole('button',{name:'Runtime Explorer',exact:true}).click();
    await page.waitForFunction(()=>document.querySelector('#runtime-fields tbody tr td:last-child')?.textContent==='7');
    assert.ok(beta.state.commands.length>0); assert.equal(alpha.state.commands.length,0);
    await page.waitForTimeout(1500); // polling keeps following the chosen entry, not the other prefix
    assert.equal(await page.locator('#runtime-status').innerText(),'Connected');
    assert.match(await page.locator('#runtime-details').innerText(),/SYNTHETIC_prefix_beta/);
    assert.equal(alpha.state.commands.length,0);
  } finally { await settle(ui?.close, alpha.close, beta.close); }
});

test('loaded-row cap also bounds a short final page and reports omitted rows honestly', {timeout:60000}, async()=>{
  const fixture=await syntheticInspector(); fixture.state.globalCount=4100; fixture.state.pageSize.globals=63; let ui;
  try {
    ui=await launchFixture(); const {page}=ui;
    await connectFixture(page,fixture.pid);
    await page.getByRole('button',{name:'Runtime Explorer',exact:true}).click();
    await page.locator('#runtime-fields tbody tr').first().waitFor();
    await page.getByRole('searchbox',{name:'Filter loaded fields',exact:true}).fill('exact_integer');
    for(let offset=63;offset<4096;offset+=63) {
      await page.getByRole('button',{name:'Load more fields',exact:true}).click();
      await page.waitForFunction(()=>!document.querySelector('#runtime-refresh-fields').disabled);
    }
    assert.match(await page.locator('#runtime-field-status').innerText(),/1 shown \/ 4096 loaded/);
    assert.match(await page.locator('#runtime-field-status').innerText(),/limit reached/);
    assert.equal(await page.getByRole('button',{name:'Load more fields',exact:true}).isDisabled(),true);
    assert.match(await page.locator('#runtime-limits').innerText(),/512-byte/);
    assert.ok(fixture.state.commands.includes('globals 4095\n'));
    await page.getByRole('button',{name:'Refresh fields',exact:true}).click();
    await page.waitForFunction(()=>document.querySelector('#runtime-field-status').textContent.includes('63 loaded'));
    assert.equal(await page.getByRole('button',{name:'Load more fields',exact:true}).isDisabled(),false);
  } finally {await settle(ui?.close,fixture.close);}
});

test('older telemetry bridges retain the update-needed message across explorer tabs', {timeout:30000}, async()=>{
  const fixture=await syntheticInspector(); fixture.state.capability=false; let ui;
  try {
    ui=await launchFixture(); const {page}=ui;
    await connectFixture(page,fixture.pid);
    await page.getByRole('button',{name:'Runtime Explorer',exact:true}).click();
    assert.match(await page.locator('#runtime-notice').innerText(),/Connector update needed/);
    await page.getByRole('button',{name:'Instances',exact:true}).click();
    assert.match(await page.locator('#runtime-notice').innerText(),/Connector update needed/);
    assert.deepEqual(fixture.state.commands,[]);
    assert.equal(await page.locator('#runtime-content').isVisible(),false);
  } finally {await settle(ui?.close,fixture.close);}
});

test('runtime panel connects through a SYNTHETIC local bridge and clears stale state', { timeout: 30000 }, async () => {
  const pid = process.pid;
  const server = net.createServer(socket => socket.end(JSON.stringify({
    protocol:1,pid,room:'SYNTHETIC_fixture_room',events:12,ageMs:0,sampledAt:Date.now(),
    runnerType:'unknown',capabilities:{inspect:true,liveCode:false,liveAssets:false}
  }) + '\n'));
  await listenChannel(server,'snapshot',pid);
  let ui;
  try {
    ui = await launchFixture(); const {page} = ui;
    await page.getByRole('button',{name:'Connect',exact:true}).click();
    await page.getByRole('button',{name:`Inspect process ${pid}`,exact:true}).click();
    await page.waitForFunction(() => document.querySelector('#runtime-status').textContent === 'Connected');
    assert.match(await page.locator('#runtime-details').innerText(),/SYNTHETIC_fixture_room/);
    assert.equal(await page.getByRole('button',{name:'Apply live',exact:true}).isDisabled(),true);
    await new Promise(resolve => server.close(resolve));
    await page.waitForFunction(() => document.querySelector('#runtime-status').textContent === 'Reconnecting…');
    assert.doesNotMatch(await page.locator('#runtime-details').innerText(),/SYNTHETIC_fixture_room/);
  } finally {
    await settle(ui?.close, () => server.listening && new Promise(resolve => server.close(resolve)));
  }
});

test('desktop starts with an honest disconnected state and local-only renderer', {timeout:30000}, async () => {
  let ui;
  try {
    ui = await launchFixture(); const {page} = ui;
    await page.getByRole('button', { name: 'Open Mod', exact: true }).waitFor();
    assert.equal(await page.locator('#runtime-status').innerText(), 'Disconnected');
    assert.equal(await page.getByRole('button', { name: 'Apply live', exact: true }).isDisabled(), true);
    assert.equal(await page.evaluate(() => typeof window.require), 'undefined');
    assert.equal(await page.locator('#asset-browser').count(), 1);
    assert.equal(await page.locator('#inspector').count(), 1);
    await page.getByRole('button', { name:'Connect', exact:true }).click();
    await page.locator('#runtime-dialog').waitFor({state:'visible'});
    assert.match(await page.locator('#runtime-dialog').innerText(), /read-only/);
  } finally {
    if (ui) await ui.close();
  }
});

test('Apply live authorizes, applies the active event buffer, and reverts without saving it', {timeout:30000}, async()=>{
  const root=await fs.mkdtemp(path.join(process.env.TMPDIR || os.tmpdir(),'runner-live-ui-'));
  const relative='code/gml_Object_obj_fixture_Step_0.gml';
  await fs.mkdir(path.join(root,'code')); await fs.writeFile(path.join(root,relative),'value = 1;\n');
  const fixture=await syntheticInspector(); fixture.state.liveCode=true; let ui;
  try {
    ui=await launchFixture([`--workspace=${root}`]); const {page}=ui;
    await page.locator(`[data-path="${relative}"]`).click();
    await connectFixture(page,fixture.pid);
    await page.waitForFunction(()=>!document.querySelector('#apply').disabled);
    await page.evaluate(()=>ace.edit('code-editor').setValue('value = 2;\n',-1));
    page.once('dialog',dialog=>dialog.accept());
    await page.getByRole('button',{name:'Apply live',exact:true}).click();
    await page.waitForTimeout(500);
    assert.match(await page.locator('#log').innerText(),/Applied live:/);
    assert.match(fixture.state.liveCommands.join(''),/^session\napply a{32} /);
    assert.equal(await fs.readFile(path.join(root,relative),'utf8'),'value = 1;\n');
    await page.getByRole('button',{name:'Revert live',exact:true}).click();
    await page.waitForFunction(()=>document.querySelector('#log').textContent.includes('Reverted live replacement.'));
    assert.match(fixture.state.liveCommands.join(''),/revert a{32} /);
    await page.getByRole('button',{name:'Disconnect',exact:true}).click();
    await page.waitForTimeout(200);
  } finally { await settle(ui?.close, fixture.close, ()=>fs.rm(root,{recursive:true,force:true})); }
});

// Replace dialog.showMessageBoxSync in the main process: every call is counted and answered with
// globalThis.__promptAnswer (0 = Keep editing, 1 = Discard and close), so no real dialog appears.
async function stubUnsavedPrompt(app, answer) {
  await app.evaluate(({dialog}, answer) => {
    globalThis.__prompts ??= []; globalThis.__promptAnswer = answer;
    dialog.showMessageBoxSync = (_window, options) => { globalThis.__prompts.push(options.message); console.log('SYNTHETIC unsaved prompt shown'); return globalThis.__promptAnswer; };
  }, answer);
}
async function dirtyGmlBuffer(root) {
  const relative='code/gml_GlobalScript_scr_fixture_live.gml';
  await fs.mkdir(path.join(root,'code')); await fs.writeFile(path.join(root,relative),'function scr_fixture_live() { return 1; }\n');
  return relative;
}

test('automated runs close a dirty GML buffer after Apply live without the unsaved-changes prompt', {timeout:45000}, async()=>{
  const root=await fs.mkdtemp(path.join(process.env.TMPDIR || os.tmpdir(),'runner-dirty-close-'));
  const relative=await dirtyGmlBuffer(root);
  const fixture=await syntheticInspector(); fixture.state.liveCode=true; let ui;
  try {
    ui=await launchFixture([`--workspace=${root}`]); const {app,page}=ui;
    await page.locator(`[data-path="${relative}"]`).click();
    await connectFixture(page,fixture.pid);
    await page.waitForFunction(()=>!document.querySelector('#apply').disabled);
    await page.locator('#code-editor').click(); // a real gesture: Chromium only asks beforeunload after user activation
    await page.evaluate(()=>ace.edit('code-editor').setValue('function scr_fixture_live() { return 2; }\n',-1));
    page.once('dialog',dialog=>dialog.accept());
    await page.getByRole('button',{name:'Apply live',exact:true}).click();
    await page.waitForFunction(()=>document.querySelector('#log').textContent.includes('Applied live:'));
    assert.match(await page.locator('#save-state').innerText(),/Unsaved changes/);
    // If the automated path were not taken, the stub answers "Keep editing": the close then never
    // finishes and ui.close() fails after CLOSE_TIMEOUT_MS instead of hanging the run.
    await stubUnsavedPrompt(app,0);
    const output=[]; app.process().stdout.on('data',chunk=>output.push(String(chunk)));
    const started=Date.now();
    await ui.close(); ui=null;
    assert.ok(Date.now()-started<CLOSE_TIMEOUT_MS);
    assert.doesNotMatch(output.join(''),/SYNTHETIC unsaved prompt shown/);
    assert.equal(await fs.readFile(path.join(root,relative),'utf8'),'function scr_fixture_live() { return 1; }\n');
  } finally { await settle(ui?.close, fixture.close, ()=>fs.rm(root,{recursive:true,force:true})); }
});

test('a normal launch still asks before discarding a dirty buffer, and Keep editing keeps it', {timeout:45000}, async()=>{
  const root=await fs.mkdtemp(path.join(process.env.TMPDIR || os.tmpdir(),'runner-dirty-prompt-'));
  const relative=await dirtyGmlBuffer(root); let ui;
  try {
    ui=await launchFixture([`--workspace=${root}`],{discardOnClose:false}); const {app,page}=ui;
    await page.locator(`[data-path="${relative}"]`).click();
    await page.locator('#code-editor').click();
    await page.evaluate(()=>ace.edit('code-editor').setValue('function scr_fixture_live() { return 3; }\n',-1));
    assert.match(await page.locator('#save-state').innerText(),/Unsaved changes/);
    await stubUnsavedPrompt(app,0);
    await app.evaluate(({BrowserWindow})=>BrowserWindow.getAllWindows()[0].close());
    await page.waitForTimeout(500);
    assert.deepEqual(await app.evaluate(()=>globalThis.__prompts),['Close without saving your changes?']);
    assert.equal(await app.evaluate(({BrowserWindow})=>BrowserWindow.getAllWindows().length),1);
    assert.equal(await page.evaluate(()=>ace.edit('code-editor').getValue()),'function scr_fixture_live() { return 3; }\n');
    await stubUnsavedPrompt(app,1); // Discard and close
    await ui.close(); ui=null;
    assert.equal(await fs.readFile(path.join(root,relative),'utf8'),'function scr_fixture_live() { return 1; }\n');
  } finally { await settle(ui?.close, ()=>fs.rm(root,{recursive:true,force:true})); }
});

test('edit a real loose event, save it, search it, and preview a sprite', { timeout: 90000 }, async () => {
  const root = await fs.mkdtemp(path.join(await fs.realpath(process.env.TMPDIR || os.tmpdir()), 'runner-workspace-'));
  const relative = 'code/gml_Object_obj_example_Create_0.gml';
  await fs.mkdir(path.join(root, 'code'));
  await fs.mkdir(path.join(root, 'sprites'));
  for(const chapter of ['chapter1_windows','chapter2_windows']) {
    await fs.mkdir(path.join(root,chapter,'code'),{recursive:true});
    await fs.writeFile(path.join(root,chapter,'code','gml_GlobalScript_skill.gml'),'return 1;\n');
  }
  await fs.writeFile(path.join(root, relative), 'var speed = 2; // sample\n');
  await fs.writeFile(path.join(root, 'sprites/spr_example_0.png'), Buffer.from('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+afo0AAAAASUVORK5CYII=', 'base64'));
  let ui;
  try {
    ui = await launchFixture([`--workspace=${root}`]); const {page} = ui;
    const errors = [];
    page.on('pageerror', error => errors.push(error.message));
    await page.locator('[data-path="' + relative + '"]').click();
    await page.locator('#code-editor').waitFor({state:'visible'});
    assert.match(await page.locator('[data-path="chapter2_windows/code/gml_GlobalScript_skill.gml"]').innerText(),/ch2/);
    await page.locator('#code-editor .ace_comment').first().waitFor({state:'visible'});
    assert.equal(await page.evaluate(() => ace.edit('code-editor').session.getMode().$id), 'ace/mode/gml');
    await page.keyboard.press('Control+f');
    await page.locator('.ace_search').waitFor({state:'visible'});
    await page.keyboard.press('Escape');
    assert.match(await page.locator('#code-editor .ace_keyword').first().innerText(),/var/);
    await page.evaluate(() => ace.edit('code-editor').setValue('speed = 3;\n', -1));
    await page.getByRole('button',{name:'Runtime Explorer',exact:true}).click();
    assert.equal(await page.locator('#code-editor').isVisible(),false);
    assert.match(await page.locator('#save-state').innerText(),/Unsaved changes/);
    await page.getByRole('button',{name:'File editor',exact:true}).click();
    assert.equal(await page.evaluate(()=>ace.edit('code-editor').getValue()),'speed = 3;\n');
    await page.getByRole('button',{name:'Runtime Explorer',exact:true}).click();
    await page.locator('[data-path="' + relative + '"]').click();
    assert.equal(await page.locator('#code-editor').isVisible(),true);
    assert.equal(await page.locator('#runtime-explorer').isVisible(),false);
    assert.equal(await page.evaluate(()=>ace.edit('code-editor').getValue()),'speed = 3;\n');
    await page.getByRole('button', { name:'Save', exact:true }).click();
    await page.waitForFunction(() => document.querySelector('#save-state').textContent === 'Saved · requires reload');
    assert.equal(await fs.readFile(path.join(root,relative),'utf8'), 'speed = 3;\n');
    await page.getByRole('button', {name:'Find in files',exact:true}).click();
    await page.getByRole('textbox',{name:'Search text',exact:true}).fill('speed = 3');
    await page.getByRole('button',{name:'Search',exact:true}).click();
    await page.locator('#results button').first().waitFor();
    assert.match(await page.locator('#results').innerText(),/speed = 3/);
    await page.locator('[data-path="sprites/spr_example_0.png"]').click();
    await page.locator('#asset-preview img').waitFor();
    await page.waitForFunction(() => document.querySelector('#asset-preview img').naturalWidth === 1);
    assert.deepEqual(errors,[]);
  } finally {
    await settle(ui?.close, () => fs.rm(root,{recursive:true,force:true}));
  }
});
