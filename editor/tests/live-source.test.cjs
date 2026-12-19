'use strict';
// Apply live source preparation (ui/live-source.js). Pure text tests; no game, no runner.
const { test } = require('node:test');
const assert = require('node:assert/strict');
const live = require('../ui/live-source.js');
const object = name => ({ name, kind: 'object' });
const script = name => ({ name, kind: 'script' });
const lineOf = (text, needle) => text.slice(0, text.indexOf(needle)).split('\n').length;

test('an object event file is that event\'s whole body', () => {
  const text = '// step\nx += 1;\n';
  assert.deepEqual(live.prepare(object('gml_Object_obj_marker_Step_0.gml'), text).targets,
    [{ target: 'gml_Object_obj_marker_Step_0', source: text, name: 'gml_Object_obj_marker_Step_0' }]);
});

test('fragments and patches are refused before anything is sent', () => {
  assert.throws(() => live.prepare(object('gml_Object_obj_time_Step_1.append.gml'), 'x = 1;'), /append\/\.prepend/);
  assert.throws(() => live.prepare(object('gml_Object_obj_writer_Draw_0.prepend.gml'), 'x = 1;'), /append\/\.prepend/);
  assert.throws(() => live.prepare(object('gml_Object_obj_x_Step_0.patch'), '@@'), /Patch files/);
  assert.throws(() => live.prepare({ name: 'spr.png', kind: 'sprite' }, ''), /Only \.gml/);
});

test('each top-level function of a script becomes a gml_Script_ body with its parameters bound', () => {
  const text = [
    '// header comment with function in it',
    'function scr_live_a(_kind, _key = "none") // trailing',
    '{',
    '    var s = "}{ not a brace";',
    '    /* } */',
    '    return string(_kind) + _key;',
    '}',
    '',
    'function scr_live_b() {',
    '    return @"verbatim } brace";',
    '}',
    ''].join('\n');
  const { targets } = live.prepare(script('gml_GlobalScript_scr_live_a.gml'), text);
  assert.deepEqual(targets.map(t => t.target), ['gml_Script_scr_live_a', 'gml_Script_scr_live_b']);
  const a = targets[0].source;
  assert.match(a, /var _kind = argument_count > 0 \? argument\[0\] : undefined;/);
  assert.match(a, /var _key = argument_count > 1 \? argument\[1\] : undefined; if \(is_undefined\(_key\)\) _key = \("none"\);/);
  assert.doesNotMatch(a, /function scr_live_a/);
  // Line numbers in the body equal the buffer's, so compiler errors point at the editor line.
  assert.equal(lineOf(a, 'return string'), lineOf(text, 'return string'));
  assert.equal(lineOf(targets[1].source, 'return @"'), lineOf(text, 'return @"'));
  assert.ok(!targets[1].source.includes('argument'));
});

test('a pre-2.3 script without declarations is the body of gml_Script_<file>', () => {
  assert.deepEqual(live.prepare(script('scr_old.gml'), 'return argument0 * 2;\n').targets,
    [{ target: 'gml_Script_scr_old', source: 'return argument0 * 2;\n', name: 'scr_old' }]);
});

test('script shapes Apply live cannot express are refused with a reason', () => {
  assert.throws(() => live.prepare(script('gml_GlobalScript_s.gml'), 'global.x = 1;\nfunction s() {}\n'), /Line 1: only function declarations/);
  assert.throws(() => live.prepare(script('gml_GlobalScript_s.gml'), '#macro K 3\nfunction s() { return K; }\n'), /only function declarations/);
  assert.throws(() => live.prepare(script('gml_GlobalScript_v.gml'), 'function Vec(_x) constructor { x = _x; }\n'), /constructor/);
  assert.throws(() => live.prepare(script('gml_GlobalScript_c.gml'), 'function Child() : Vec() constructor {}\n'), /constructor/);
  assert.throws(() => live.prepare(script('gml_GlobalScript_d.gml'), 'function d() {}\nfunction d() {}\n'), /declared twice/);
  assert.throws(() => live.prepare(script('gml_GlobalScript_u.gml'), 'function u() {\n  return "x;\n}\n'), /Unterminated string/);
  assert.throws(() => live.prepare(script('gml_GlobalScript_u.gml'), 'function u() {\n'), /Unclosed/);
  assert.throws(() => live.prepare(script('gml_GlobalScript_e.gml'), '// nothing\n'), /declares no functions/);
});

test('bodies over the runner limit are refused locally', () => {
  const big = 'x = 1;\n'.repeat(Math.ceil(live.MAX_SOURCE_BYTES / 7) + 1);
  assert.throws(() => live.prepare(object('gml_Object_o_Step_0.gml'), big), /at most 65536 bytes/);
});

test('compiler messages map to an editor line', () => {
  assert.equal(live.errorLine('compile failed: Unexpected token around line 12, column 5\n'), 12);
  assert.equal(live.errorLine('Lexer error on line 3, column 1'), 3);
  assert.equal(live.errorLine('target not found'), 0);
});
