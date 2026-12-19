'use strict';
// Decide what happens when the window is closed while the renderer reports unsaved files.
//
// People always get the native "Keep editing / Discard and close" prompt. Automated runs
// (Playwright UI tests and the live probe) cannot answer a synchronous native dialog, so a
// close with a dirty buffer would hang until someone clicked it. Those runs pass
// TEST_DISCARD_SWITCH; it is honoured only when the process also has a remote-debugging port,
// i.e. when an automation client already controls the app (Playwright's Electron launcher
// always adds --remote-debugging-port=0). A normal launch with the switch alone still prompts.
// Read in the main process only; the sandboxed renderer never sees it.
const TEST_DISCARD_SWITCH = '--test-discard-unsaved-on-close';
const KEEP = 0, DISCARD = 1; // button indices of the native prompt

// commandLine: Electron's app.commandLine (hasSwitch takes the name without dashes).
function automatedDiscard(commandLine) {
  return commandLine.hasSwitch(TEST_DISCARD_SWITCH.slice(2)) && commandLine.hasSwitch('remote-debugging-port');
}

// ask() shows the native prompt and returns the chosen button index. Returns true when the
// close may proceed and the unsaved buffers are dropped.
function discardOnUnload(automated, ask) {
  if (automated) return true;
  return ask() === DISCARD;
}

module.exports = { TEST_DISCARD_SWITCH, KEEP, DISCARD, automatedDiscard, discardOnUnload };
