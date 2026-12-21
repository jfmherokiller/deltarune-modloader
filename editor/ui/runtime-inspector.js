'use strict';
// The renderer only consumes display strings. It never evaluates GML. Tier B scalar writes
// (ROADMAP 13) are explicit: Enable writes per connection, then edit one value cell at a time
// (Enter applies, Escape discards). The runner checks the expected value and reports readback.
// onDecompile(name): Decompile live code for a script row or a typed code entry name (ROADMAP 68);
// the studio owns the live session and the resulting buffer.
window.createRuntimeInspector = function createRuntimeInspector(api, { onWriteStateChange = () => {}, onDecompile = null } = {}) {
  const $ = selector => document.querySelector(selector);
  const LIMIT = 4096, HISTORY_LIMIT = 50;
  const scalar = window.RunnerScalar;
  const node = (tag,text,className) => {
    const result=document.createElement(tag);
    if(text!==undefined) result.textContent=text;
    if(className) result.className=className;
    return result;
  };
  const empty = () => ({rows:[],more:false,busy:false,error:'',sample:null,ticket:0});
  let fields=empty(), instances=empty();
  let scriptRows=[], scriptSort={key:'calls',descending:true};
  // Decompile live code: VM runners with live code only; YYC and others say why (capabilities unchanged).
  let decompileState={available:false,note:''};
  let pid=null, runtime=null, room=null, capable=false, visible=false, mode='globals', selected=null, generation=0;
  // Writes: capability from telemetry; `writes` is this connection's authorization.
  let writeCapable=false, writes={enabled:false,busy:false,runnerType:null}, editing=null, writeNotice=null;
  let rowState=new Map(), history=[];
  let notice='Connect to a runtime to inspect variables. No mod folder is required.';
  const available=()=>pid!==null && capable;
  function clear(message) {
    ++generation;
    fields=empty(); instances=empty(); selected=null; editing=null; rowState=new Map();
    notice=message;
    render();
  }
  function sampleAge() {
    const descriptions=[];
    for(const [label,state] of [['Fields',fields],['Instances',instances]]) {
      if(!state.sample) continue;
      const age=Math.max(0,Math.round(state.sample.ageMs+performance.now()-state.sample.received));
      descriptions.push(`${label}: oldest loaded page ${age.toLocaleString()} ms ago (${new Date(state.sample.sampledAt).toLocaleTimeString()})`);
    }
    $('#runtime-sample-age').textContent=descriptions.join(' · ') || 'No variable sample';
  }
  function stateText(state,count,label) {
    if(state.error) return `Request failed: ${state.error}. Previous ${label} cleared. Refresh to retry.`;
    if(state.busy) return `Loading ${label}…${state.rows.length ? ` ${state.rows.length} previously loaded rows.` : ''}`;
    if(!state.sample) return label==='fields' && mode==='instances' && selected===null ? 'Select an instance to inspect its fields.' : `Refresh to load ${label}.`;
    const ending=state.more ? state.rows.length>=LIMIT ? 'Loaded-row limit reached; additional rows not displayed.' : 'Partial list — more rows available.' : 'End of reported list.';
    return `${count} shown / ${state.rows.length} loaded. ${ending}`;
  }
  function renderFields() {
    const query=$('#runtime-field-filter').value.toLowerCase();
    const shown=fields.rows.filter(item=>[item.name,item.type,item.source,item.value].some(value=>String(value).toLowerCase().includes(query)));
    const body=$('#runtime-fields tbody');
    const active=document.activeElement, focusKey=body.contains(active) ? active.dataset.editKey : undefined;
    const focusTag=active?.tagName, caret=focusTag==='INPUT' ? [active.selectionStart,active.selectionEnd] : null;
    body.replaceChildren();
    for(const item of shown) {
      const row=node('tr');
      for(const key of ['name','type','source']) row.append(node('td',item[key]));
      row.append(valueCell(item,row));
      body.append(row);
    }
    if(focusKey!==undefined) {
      const cellFor=tag=>body.querySelector(`${tag}[data-edit-key="${CSS.escape(focusKey)}"]`);
      const target=(focusTag==='INPUT' && cellFor('input')) || cellFor('td');
      target?.focus();
      if(target?.tagName==='INPUT' && caret) target.setSelectionRange(...caret);
    }
    $('#runtime-field-title').textContent=mode==='globals' ? 'Global variables' : selected===null ? 'Instance fields' : `Instance ${selected}`;
    $('#runtime-field-status').textContent=stateText(fields,shown.length,'fields');
    $('#runtime-field-status').classList.toggle('runtime-error',!!fields.error);
    $('#runtime-refresh-fields').disabled=!available() || fields.busy || (mode==='instances' && selected===null);
    $('#runtime-more-fields').hidden=!fields.more;
    $('#runtime-more-fields').disabled=!available() || fields.busy || fields.rows.length>=LIMIT;
  }
  // ---- Tier B scalar edits -----------------------------------------------------------------
  const targetKey=()=>mode==='globals' ? 'global' : selected;
  const editKey=(target,name)=>`${target}\u0000${name}`;
  function targetFor() {
    if(mode==='globals') return {target:'global',object:'',label:'global'};
    const object=instances.rows.find(row=>row.id===selected)?.object;
    return object===undefined ? null : {target:selected,object,label:`${object} #${selected}`};
  }
  const editable=item=>writes.enabled && !writes.busy && item.readOnly===false && scalar.writableType(item.type) && targetFor()!==null;
  function valueCell(item,row) {
    const key=editKey(targetKey(),item.name), state=rowState.get(key);
    const cell=node('td',undefined,'runtime-value');
    cell.dataset.editKey=key;
    if(state) { row.classList.add(`write-${state.status}`); row.title=state.message; }
    if(editing && editing.key===key) {
      const input=node('input');
      input.dataset.editKey=key; input.value=editing.text; input.spellcheck=false;
      input.setAttribute('aria-label',`New value for ${item.name}`);
      input.setAttribute('aria-invalid',String(!!editing.error));
      input.title=editing.error || `Enter applies · Escape discards · was ${editing.expected}`;
      input.disabled=editing.busy;
      input.oninput=()=>{ editing.text=input.value; editing.error=scalar.validate(editing.type,input.value); input.setAttribute('aria-invalid',String(!!editing.error)); input.title=editing.error || 'Enter applies · Escape discards'; };
      input.onkeydown=event=>{
        if(event.key==='Enter') { event.preventDefault(); commit(); }
        else if(event.key==='Escape') { event.preventDefault(); event.stopPropagation(); cancelEdit(); }
      };
      cell.append(input);
      if(editing.error) { cell.classList.add('runtime-edit-invalid'); }
      return cell;
    }
    cell.textContent=item.value;
    if(editable(item)) {
      cell.tabIndex=0; cell.classList.add('editable');
      cell.title='Double-click or press Enter to edit';
      cell.ondblclick=()=>startEdit(item);
      cell.onkeydown=event=>{ if(event.key==='Enter' || event.key==='F2') { event.preventDefault(); startEdit(item); } };
    } else if(writes.enabled) cell.title=item.reason || (scalar.writableType(item.type) ? 'Read-only' : `Read-only: ${item.type} is not an editable scalar type`);
    return cell;
  }
  function startEdit(item) {
    const target=targetFor();
    if(!editable(item) || !target) return;
    editing={key:editKey(targetKey(),item.name),name:item.name,type:item.type,source:item.source,expected:item.value,text:item.value,error:null,busy:false,...target};
    renderFields();
    const input=$(`#runtime-fields input[data-edit-key="${CSS.escape(editing.key)}"]`);
    if(input) { input.focus(); input.select(); }
  }
  function cancelEdit() {
    const key=editing?.key; editing=null; renderFields();
    if(key) $(`#runtime-fields td[data-edit-key="${CSS.escape(key)}"]`)?.focus();
  }
  function setWriteNotice(text,kind='') { writeNotice=text ? {text,kind} : null; renderWriteStatus(); }
  async function commit() {
    const edit=editing;
    if(!edit || edit.busy) return;
    edit.error=scalar.validate(edit.type,edit.text);
    if(edit.error) { renderFields(); return; }
    if(edit.text===edit.expected) { cancelEdit(); return; } // nothing to write
    edit.busy=true; renderFields();
    const field={room,target:edit.target,object:edit.object,source:edit.source,name:edit.name,type:edit.type,expected:edit.expected,value:edit.text};
    const result=await submit(field,edit.label);
    if(!result || editing!==edit) return;
    edit.busy=false;
    // A bad value keeps the editor open; any other refusal closes it and marks the row.
    if(result.outcome==='rejected' && result.code==='type') { edit.error=result.error; renderFields(); return; }
    editing=null; renderFields();
    $(`#runtime-fields td[data-edit-key="${CSS.escape(edit.key)}"]`)?.focus();
  }
  // Sends one guarded write and records it. Resolves to null if the context changed meanwhile.
  async function submit(field,label,undoOf=null) {
    const currentGeneration=generation, currentPid=pid;
    writes.busy=true; renderWrites();
    let result;
    try { result=await api.write(runtime,field); }
    catch(error) { result={outcome:'rejected',code:'client',error:(error.message || String(error)).replace(/^Error invoking remote method '[^']+': (Error: )?/,''),before:null,after:null,matches:false}; }
    if(pid!==currentPid) return null; // disconnected or another process: history was cleared
    writes.busy=false;
    record(field,label,result,undoOf,currentGeneration===generation);
    return currentGeneration===generation ? result : null;
  }
  function record(field,label,result,undoOf,sameContext) {
    const key=editKey(field.target,field.name);
    const entry={field,label,result,undoOf,undone:false,time:new Date()};
    history.unshift(entry); history.length=Math.min(history.length,HISTORY_LIMIT);
    if(result.outcome==='applied') {
      if(undoOf && result.matches) undoOf.undone=true;
      const after=result.after;
      if(sameContext && after) {
        // Show the runner's readback, not the submitted text.
        const row=field.target===targetKey() ? fields.rows.find(item=>item.name===field.name) : null;
        if(row) { row.value=after.value; row.type=after.type; }
      }
      rowState.set(key,result.matches ? {status:'written',message:`Written: ${result.before?.value} → ${after?.value}`} :
        {status:'readback',message:`Written, but the game now holds ${after ? after.value : 'an unreadable value'} (requested ${field.value})`});
      setWriteNotice(result.matches ? `${label}.${field.name} = ${after.value} (read back${result.reconciled ? ' after reconciling an unanswered request' : ''})` :
        `${label}.${field.name}: requested ${field.value}, game holds ${after ? after.value : 'unknown'}. ${result.error || ''}`, result.matches ? 'success' : 'warning');
    } else if(result.outcome==='unknown') {
      rowState.set(key,{status:'unknown',message:result.error});
      setWriteNotice(`${label}.${field.name}: ${result.error}`,'error');
    } else {
      rowState.set(key,{status:result.code==='stale' ? 'stale' : 'error',message:result.error});
      setWriteNotice(`${label}.${field.name} not written: ${result.error}`,'error');
      if(result.code==='session') revokeWrites('The game process no longer matches this write session. Enable writes again.');
    }
    renderFields(); renderHistory(); renderWrites();
  }
  function undo(entry) {
    const {field,result}=entry;
    if(!writes.enabled || writes.busy || entry.undone || result.outcome!=='applied' || !result.before || !result.after || result.before.type!==result.after.type) return;
    submit({...field,room,expected:result.after.value,value:result.before.value,type:result.after.type},entry.label,entry);
  }
  function renderHistory() {
    const list=$('#runtime-history-list'); list.replaceChildren();
    $('#runtime-history').hidden=!history.length;
    for(const entry of history) {
      const {field,result}=entry;
      const item=node('li',undefined,`history-${result.outcome}`);
      const outcome=result.outcome==='applied' ? (result.matches ? 'applied' : 'applied (readback differs)') : result.outcome==='unknown' ? 'outcome unknown' : `rejected (${result.code})`;
      item.append(node('span',`${entry.undoOf ? 'Undo ' : ''}${entry.label}.${field.name}: ${result.before ? result.before.value : field.expected} → requested ${field.value} → ${result.after ? result.after.value : '—'} · ${outcome}`));
      if(result.error && result.outcome!=='applied') item.title=result.error;
      if(result.outcome==='applied' && !entry.undoOf && result.before && result.after && result.before.type===result.after.type) {
        const button=node('button',entry.undone ? 'Undone' : 'Undo');
        button.disabled=entry.undone || !writes.enabled || writes.busy;
        button.title=`Restore ${result.before.value} if the value is still ${result.after.value}`;
        button.setAttribute('aria-label',`Undo ${field.name} to ${result.before.value}`);
        button.onclick=()=>undo(entry);
        item.append(button);
      }
      list.append(item);
    }
  }
  function renderWriteStatus() {
    const status=$('#runtime-write-status');
    status.hidden=!writeNotice; status.textContent=writeNotice?.text || '';
    status.className=writeNotice ? `runtime-write-${writeNotice.kind || 'info'}` : '';
  }
  function renderWrites() {
    const badge=$('#runtime-write-badge'), button=$('#runtime-writes');
    badge.textContent=writes.enabled ? `Writes enabled${writes.runnerType ? ` · ${writes.runnerType.toUpperCase()}` : ''}` : 'Read-only';
    badge.classList.toggle('writes-enabled',writes.enabled);
    button.hidden=!(available() && writeCapable);
    button.textContent=writes.enabled ? 'Disable writes' : 'Enable writes…';
    button.disabled=writes.busy;
    onWriteStateChange(writes.enabled);
    renderWriteStatus();
  }
  function revokeWrites(message) {
    const wasEnabled=writes.enabled, revokeRuntime=runtime;
    writes={enabled:false,busy:false,runnerType:null}; editing=null;
    if(wasEnabled && revokeRuntime!==null && typeof api.revokeWrites==='function') api.revokeWrites(revokeRuntime).catch(()=>{});
    if(message) setWriteNotice(message,'info');
    renderFields(); renderHistory(); renderWrites();
  }
  async function requestWrites() {
    if(writes.enabled) { revokeWrites('Writes disabled. The explorer is read-only again.'); return; }
    const dialog=$('#runtime-write-dialog');
    dialog.returnValue='';
    dialog.showModal();
    await new Promise(resolve=>dialog.addEventListener('close',resolve,{once:true}));
    if(dialog.returnValue!=='enable' || !available() || !writeCapable) return;
    const currentPid=pid, currentRuntime=runtime, currentGeneration=generation;
    writes.busy=true; renderWrites();
    try {
      const granted=await api.authorizeWrites(currentRuntime);
      if(pid!==currentPid) return;
      writes={enabled:true,busy:false,runnerType:granted.runnerType};
      setWriteNotice(`Writes enabled for process ${currentPid}. Double-click a value (or select it and press Enter) to edit; Enter applies, Escape discards.`,'info');
    } catch(error) {
      if(pid!==currentPid) return;
      writes.busy=false;
      setWriteNotice(`Could not enable writes: ${(error.message || String(error)).replace(/^Error invoking remote method '[^']+': (Error: )?/,'')}`,'error');
    }
    if(currentGeneration===generation) renderFields();
    renderHistory(); renderWrites();
  }
  function renderInstances() {
    const query=$('#runtime-instance-filter').value.toLowerCase();
    const shown=instances.rows.filter(item=>`${item.object} ${item.id}`.toLowerCase().includes(query));
    const groups=new Map();
    for(const item of shown) {
      if(!groups.has(item.object)) groups.set(item.object,[]);
      groups.get(item.object).push(item);
    }
    const host=$('#runtime-object-groups'); host.replaceChildren();
    for(const [object,items] of groups) {
      const group=node('details'); group.open=true;
      group.append(node('summary',`${object} (${items.length} loaded)`));
      for(const item of items) {
        const button=node('button',`#${item.id}`,selected===item.id ? 'selected' : '');
        button.dataset.instanceId=String(item.id);
        button.setAttribute('aria-label',`Inspect instance ${item.id}`);
        button.setAttribute('aria-pressed',String(selected===item.id));
        button.onclick=()=>{
          selected=item.id; fields=empty(); $('#runtime-field-filter').value='';
          // Replacing the state object invalidates pending requests for the previous target.
          render(); request('fields');
        };
        group.append(button);
      }
      host.append(group);
    }
    $('#runtime-instance-status').textContent=stateText(instances,shown.length,'instances');
    $('#runtime-instance-status').classList.toggle('runtime-error',!!instances.error);
    $('#runtime-refresh-instances').disabled=!available() || instances.busy;
    $('#runtime-more-instances').hidden=!instances.more;
    $('#runtime-more-instances').disabled=!available() || instances.busy || instances.rows.length>=LIMIT;
  }
  function renderScripts() {
    const query=$('#runtime-script-filter').value.toLowerCase();
    const rows=scriptRows.filter(row=>row.name.toLowerCase().includes(query)).sort((a,b)=>{
      const order=scriptSort.key==='calls' ? a.calls-b.calls : a.name.localeCompare(b.name);
      return scriptSort.descending ? -order : order;
    });
    const body=$('#runtime-scripts tbody'); body.replaceChildren();
    for(const row of rows) {
      const tr=node('tr'); tr.append(node('td',row.name),node('td',String(row.calls)),node('td',row.address ? `0x${row.address.toString(16)}` : '—'));
      const action=node('td');
      if(onDecompile && decompileState.available) {
        const button=node('button','Decompile'); button.title='Decompile live code: the GML this script runs now (generated from the VM bytecode)';
        button.setAttribute('aria-label',`Decompile live code of ${row.name}`); button.onclick=()=>onDecompile(row.name); action.append(button);
      } else action.textContent='—';
      tr.append(action); body.append(tr);
    }
    $('#runtime-decompile-form').hidden=!onDecompile || pid===null;
    $('#runtime-decompile-submit').disabled=!decompileState.available;
    $('#runtime-decompile-note').textContent=decompileState.note;
    $('#runtime-script-status').textContent=pid===null ? 'Connect to a runtime to view call counts.' :
      rows.length ? `${rows.length} shown / ${scriptRows.length} counted. Refreshes every telemetry sample.` : 'No counted script calls yet.';
  }
  function render() {
    $('#runtime-context').textContent=pid===null ? 'No process attached' : `Process ${pid} · Room ${room ?? 'unknown'}`;
    $('#runtime-notice').textContent=notice;
    $('#runtime-notice').hidden=!notice;
    $('#runtime-content').hidden=!available();
    $('#runtime-instance-browser').hidden=mode!=='instances';
    $('#runtime-script-panel').hidden=mode!=='scripts';
    $('#runtime-field-panel').hidden=mode==='scripts';
    $('#runtime-content').classList.toggle('with-instances',mode==='instances');
    for(const kind of ['globals','instances','scripts']) {
      $(`#runtime-${kind==='scripts' ? 'scripts-tab' : kind}`).classList.toggle('active',mode===kind);
      $(`#runtime-${kind==='scripts' ? 'scripts-tab' : kind}`).setAttribute('aria-pressed',String(mode===kind));
    }
    renderFields(); renderInstances(); renderScripts(); sampleAge(); renderWrites();
  }
  async function request(section,append=false) {
    if(!available()) return;
    if(section==='fields' && mode==='instances' && selected===null) return;
    let state=section==='fields' ? fields : instances;
    if(state.busy || (append && (!state.more || state.rows.length>=LIMIT))) return;
    if(!append) {
      state=empty();
      if(section==='fields') fields=state;
      else { instances=state; fields=empty(); selected=null; }
    }
    const kind=section==='instances' ? 'instances' : mode==='globals' ? 'globals' : 'instance';
    const target=kind==='instance' ? selected : null;
    const query={kind,offset:append ? state.rows.length : 0};
    if(kind==='instance') query.instanceId=target;
    const currentGeneration=generation, currentPid=pid, currentRoom=room, ticket=++state.ticket;
    const current=()=>generation===currentGeneration && pid===currentPid && room===currentRoom &&
      state===(section==='fields' ? fields : instances) && state.ticket===ticket;
    state.busy=true; state.error=''; notice=''; render();
    try {
      const result=await api.inspect(runtime,query);
      if(!current()) return;
      if(result.error!==null) throw new Error(result.error || 'The bridge reported an inspection error');
      if(result.room!==currentRoom) {
        clear('Room changed during inspection. Values cleared; refresh after telemetry updates.');
        return;
      }
      if(result.protocol!==2 || result.pid!==currentPid || result.kind!==kind || result.target!==target ||
        result.offset!==query.offset || !Array.isArray(result.items) || result.items.length>64 ||
        (result.hasMore && !result.items.length)) throw new Error('Invalid inspection page');
      const remaining=LIMIT-state.rows.length;
      state.rows.push(...result.items.slice(0,remaining));
      state.more=result.hasMore || result.items.length>remaining;
      // Keep the oldest page's age so appending never makes older values look fresh.
      if(!state.sample) state.sample={sampledAt:result.sampledAt,ageMs:result.ageMs,received:performance.now()};
    } catch(error) {
      if(!current()) return;
      state.rows=[]; state.more=false; state.sample=null; state.error=error.message || String(error);
      if(section==='instances') { fields=empty(); selected=null; }
    } finally {
      if(current()) { state.busy=false; render(); }
    }
  }
  function changeMode(next) {
    if(mode===next) return;
    mode=next;
    clear(available() ? '' : notice); $('#runtime-field-filter').value=''; $('#runtime-instance-filter').value='';
    if(mode!=='scripts') request(mode==='globals' ? 'fields' : 'instances');
  }
  $('#runtime-globals').onclick=()=>changeMode('globals');
  $('#runtime-instances').onclick=()=>changeMode('instances');
  $('#runtime-scripts-tab').onclick=()=>changeMode('scripts');
  $('#runtime-script-filter').oninput=renderScripts;
  $('#runtime-decompile-form').onsubmit=event=>{
    event.preventDefault();
    const name=$('#runtime-decompile-target').value.trim();
    if(!/^[A-Za-z0-9_@]{1,200}$/.test(name)) { $('#runtime-decompile-note').textContent='Enter a script or code entry name, e.g. gml_Object_obj_example_Step_0.'; return; }
    if(onDecompile && decompileState.available) onDecompile(name);
  };
  for(const button of document.querySelectorAll('#runtime-scripts [data-sort]')) button.onclick=()=>{
    const key=button.dataset.sort; scriptSort={key,descending:scriptSort.key===key ? !scriptSort.descending : key==='calls'}; renderScripts();
  };
  $('#runtime-field-filter').oninput=renderFields;
  $('#runtime-instance-filter').oninput=renderInstances;
  $('#runtime-refresh-fields').onclick=()=>request('fields');
  $('#runtime-more-fields').onclick=()=>request('fields',true);
  $('#runtime-refresh-instances').onclick=()=>request('instances');
  $('#runtime-more-instances').onclick=()=>request('instances',true);
  $('#runtime-writes').onclick=()=>requestWrites();
  // This timer only ages the displayed sample. Inspection is never polled.
  const ageTimer=setInterval(()=>{ if(visible) sampleAge(); },1000);
  window.addEventListener('beforeunload',()=>clearInterval(ageTimer));
  render();
  return {
    setVisible(value) {
      visible=value;
      if(value && available() && mode!=='scripts' && !fields.sample && !instances.sample && !fields.busy && !instances.busy && !fields.error && !instances.error)
        request(mode==='globals' ? 'fields' : 'instances');
    },
    snapshot(sample, nextRuntime=sample.pid) {
      runtime=nextRuntime;
      if(Array.isArray(sample.scripts)) scriptRows=sample.scripts;
      decompileState=sample.runnerType==='yyc' ? {available:false,note:'Decompile live code is VM-only: this game is YYC (compiled native code has no bytecode).'} :
        sample.runnerType!=='vm' ? {available:false,note:'Decompile live code needs the VM runner; the runner type is not known yet.'} :
        !sample.capabilities?.liveCode ? {available:false,note:'Decompile live code needs the in-game compiler (live code unavailable on this runner).'} :
        {available:true,note:'Generated from the bytecode the VM runs now; comments, formatting and discarded local names cannot be recovered.'};
      const wasConnected=pid!==null;
      const nextCapability=sample.capabilities?.inspectVariables===true && typeof api.inspect==='function';
      const nextWrites=nextCapability && sample.capabilities?.writeScalars===true && typeof api.write==='function';
      // A different process never inherits a write session or its history.
      if(sample.pid!==pid || !nextWrites) {
        if(writes.enabled) revokeWrites(sample.pid!==pid ? 'Runtime process changed. Writes are disabled; enable them again for this process.' : 'This bridge no longer offers writes.');
        if(sample.pid!==pid) { history=[]; writeNotice=null; renderHistory(); }
      }
      const changed=sample.pid!==pid || sample.room!==room || nextCapability!==capable || nextWrites!==writeCapable;
      pid=sample.pid; room=sample.room; capable=nextCapability; writeCapable=nextWrites;
      if(!changed) { renderScripts(); return; }
      clear(!capable ? 'Connector update needed: this bridge does not support variable inspection. Update RunnerEditor and reconnect.' :
        wasConnected ? 'Runtime context changed. Previous values cleared. Refresh to inspect this room.' : '');
      if(!wasConnected && visible && capable) request(mode==='globals' ? 'fields' : 'instances');
    },
    disconnect(reason='Disconnected') {
      decompileState={available:false,note:''};
      if(writes.enabled) revokeWrites();
      history=[]; writeNotice=null; renderHistory();
      pid=null; room=null; capable=false; writeCapable=false;
      clear(`${reason}. Connect to a runtime to inspect variables. No mod folder is required.`);
      renderScripts();
    }
  };
};
