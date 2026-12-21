const { contextBridge, ipcRenderer } = require('electron');
contextBridge.exposeInMainWorld('editorAPI', {
  initial: () => ipcRenderer.invoke('workspace:initial'),
  choose: () => ipcRenderer.invoke('workspace:choose'),
  index: () => ipcRenderer.invoke('workspace:index'),
  read: path => ipcRenderer.invoke('workspace:read', path),
  save: (path, text, revision) => ipcRenderer.invoke('workspace:save', path, text, revision),
  saveToMod: (entry, dataDir, text) => ipcRenderer.invoke('workspace:saveToMod', entry, dataDir, text),
  search: query => ipcRenderer.invoke('workspace:search', query),
  discover: () => ipcRenderer.invoke('runtime:discover'),
  snapshot: pid => ipcRenderer.invoke('runtime:snapshot', pid),
  inspect: (pid, query) => ipcRenderer.invoke('runtime:inspect', pid, query),
  authorizeWrites: pid => ipcRenderer.invoke('runtime:authorizeWrites', pid),
  revokeWrites: pid => ipcRenderer.invoke('runtime:revokeWrites', pid),
  write: (pid, field) => ipcRenderer.invoke('runtime:write', pid, field),
  authorizeLiveCode: pid => ipcRenderer.invoke('runtime:authorizeLiveCode', pid),
  applyLiveCode: (pid, target, source) => ipcRenderer.invoke('runtime:applyLiveCode', pid, target, source),
  decompileLiveCode: (pid, target) => ipcRenderer.invoke('runtime:decompileLiveCode', pid, target),
  revertLiveCode: (pid, id) => ipcRenderer.invoke('runtime:revertLiveCode', pid, id),
  heartbeatLiveCode: pid => ipcRenderer.invoke('runtime:heartbeatLiveCode', pid),
  releaseLiveCode: pid => ipcRenderer.invoke('runtime:releaseLiveCode', pid)
});
