'use strict';
// The unsaved-changes decision in the main process (lib/close-guard.cjs), without showing a dialog.
const { test } = require('node:test');
const assert = require('node:assert/strict');
const { TEST_DISCARD_SWITCH, KEEP, DISCARD, automatedDiscard, discardOnUnload } = require('../lib/close-guard.cjs');

const commandLine = (...switches) => ({ hasSwitch: name => switches.includes(name) });

test('the test discard switch is honoured only together with an automation debugging port', () => {
  const name = TEST_DISCARD_SWITCH.slice(2);
  assert.equal(automatedDiscard(commandLine(name, 'remote-debugging-port')), true);
  assert.equal(automatedDiscard(commandLine(name)), false, 'a normal launch with the switch alone still prompts');
  assert.equal(automatedDiscard(commandLine('remote-debugging-port')), false, 'automation without the switch still prompts');
  assert.equal(automatedDiscard(commandLine()), false);
});

test('normal launches ask and follow the answer; automated runs discard without asking', () => {
  let asked = 0;
  const ask = answer => () => { asked++; return answer; };
  assert.equal(discardOnUnload(false, ask(KEEP)), false);
  assert.equal(discardOnUnload(false, ask(DISCARD)), true);
  assert.equal(asked, 2);
  assert.equal(discardOnUnload(true, ask(KEEP)), true);
  assert.equal(asked, 2, 'no prompt in an automated run');
});
