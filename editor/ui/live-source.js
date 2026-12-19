'use strict';
// Apply live (ROADMAP 16): turns the active editor buffer into the runner targets and GML bodies
// that RunnerLive-<pid> accepts. The runner replaces one existing code entry per request with a
// compiled *body*, so:
// - an object event file (gml_Object_<obj>_<Event>_<n>.gml) is that event's whole body;
// - a 2.3+ script file declares functions (`function scr_x(a, b) { ... }`): each top-level function
//   becomes the body of gml_Script_<name>, with its named parameters bound from argument[i];
// - a script file without declarations (pre-2.3 style) is the body of gml_Script_<file name>;
// - .append/.prepend fragments and .patch files are refused: they are not whole bodies, and the
//   original code they would be combined with is not available to the editor.
// Line numbers of every generated body match the buffer, so compiler errors point at the editor.
// Loaded as a classic script in the renderer (window.RunnerLiveSource) and with require() in Node.
(function (root, factory) {
  const api = factory();
  if (typeof module === 'object' && module.exports) module.exports = api;
  else root.RunnerLiveSource = api;
}(typeof self !== 'undefined' ? self : this, function () {
  const MAX_SOURCE_BYTES = 65536; // LiveSourceMax in editor/runtime/source/LiveCode.hpp
  const utf8Bytes = text => new TextEncoder().encode(text).length;
  const IDENT = /[A-Za-z0-9_]/;

  // Skips one comment or string starting at i; returns the index after it, or i if none starts there.
  function skipTrivia(text, i) {
    const c = text[i], n = text[i + 1];
    if (c === '/' && n === '/') { const e = text.indexOf('\n', i); return e < 0 ? text.length : e; }
    if (c === '/' && n === '*') { const e = text.indexOf('*/', i + 2); if (e < 0) throw new Error('Unterminated /* comment'); return e + 2; }
    if (c === '@' && (n === '"' || n === "'")) { const e = text.indexOf(n, i + 2); if (e < 0) throw new Error('Unterminated string'); return e + 1; }
    let start = i;
    if (c === '$' && n === '"') start = i + 1;
    const q = text[start];
    if (q === '"' || q === "'") {
      for (let j = start + 1; j < text.length; j++) {
        if (text[j] === '\\') { j++; continue; }
        if (text[j] === q) return j + 1;
        if (text[j] === '\n') break;
      }
      throw new Error('Unterminated string');
    }
    return i;
  }
  // Index of the bracket that closes the one at `open`, skipping strings and comments.
  function matching(text, open) {
    const pairs = { '{': '}', '(': ')', '[': ']' }, stack = [pairs[text[open]]];
    for (let i = open + 1; i < text.length;) {
      const next = skipTrivia(text, i);
      if (next !== i) { i = next; continue; }
      const c = text[i];
      if (pairs[c]) stack.push(pairs[c]);
      else if (c === '}' || c === ')' || c === ']') {
        if (stack.pop() !== c) throw new Error(`Unbalanced '${c}'`);
        if (!stack.length) return i;
      }
      i++;
    }
    throw new Error(`Unclosed '${text[open]}'`);
  }
  function skipSpace(text, i) {
    for (;;) {
      while (i < text.length && /\s/.test(text[i])) i++;
      const next = text[i] === '/' ? skipTrivia(text, i) : i;
      if (next === i) return i;
      i = next;
    }
  }
  function identifier(text, i) {
    const m = /^[A-Za-z_][A-Za-z0-9_]*/.exec(text.slice(i, i + 256));
    return m ? m[0] : '';
  }
  // Splits a parameter list at top-level commas.
  function splitParams(text) {
    const parts = []; let start = 0;
    for (let i = 0; i < text.length;) {
      const next = skipTrivia(text, i);
      if (next !== i) { i = next; continue; }
      const c = text[i];
      if (c === '(' || c === '[' || c === '{') { i = matching(text, i) + 1; continue; }
      if (c === ',') { parts.push(text.slice(start, i)); start = i + 1; }
      i++;
    }
    const last = text.slice(start);
    if (last.trim() || parts.length) parts.push(last);
    return parts.map(p => p.replace(/\/\/[^\n]*|\/\*[\s\S]*?\*\//g, '').trim());
  }
  function prologue(params) {
    return params.map((p, i) => {
      const m = /^([A-Za-z_][A-Za-z0-9_]*)\s*(?:=\s*([\s\S]+))?$/.exec(p);
      if (!m) throw new Error(`Unsupported parameter "${p}"`);
      const bind = `var ${m[1]} = argument_count > ${i} ? argument[${i}] : undefined;`;
      return m[2] === undefined ? bind : `${bind} if (is_undefined(${m[1]})) ${m[1]} = (${m[2].replace(/\s*\n\s*/g, ' ')});`;
    }).join(' ');
  }
  // Top-level `function name(params) { body }` declarations of a script file.
  function declarations(text) {
    const found = [];
    let i = 0;
    for (;;) {
      i = skipSpace(text, i);
      if (i >= text.length) return found;
      if (text[i] === ';') { i++; continue; }
      const word = identifier(text, i);
      if (word !== 'function' || (i > 0 && IDENT.test(text[i - 1]))) {
        const line = text.slice(0, i).split('\n').length;
        throw new Error(`Line ${line}: only function declarations may appear at the top level of a script for Apply live (found "${(word || text[i])}")`);
      }
      const at = i; i = skipSpace(text, i + word.length);
      const name = identifier(text, i);
      if (!name) throw new Error(`Line ${text.slice(0, at).split('\n').length}: anonymous top-level function`);
      i = skipSpace(text, i + name.length);
      if (text[i] !== '(') throw new Error(`Function ${name}: expected "("`);
      const close = matching(text, i);
      const params = splitParams(text.slice(i + 1, close));
      i = skipSpace(text, close + 1);
      if (text[i] === ':' || identifier(text, i) === 'constructor')
        throw new Error(`Function ${name} is a constructor; Apply live cannot replace constructors`);
      if (text[i] !== '{') throw new Error(`Function ${name}: expected "{"`);
      const end = matching(text, i);
      found.push({ name, params, open: i, close: end });
      i = end + 1;
    }
  }
  function checkSize(target, source) {
    if (utf8Bytes(source) > MAX_SOURCE_BYTES) throw new Error(`${target} is ${utf8Bytes(source)} bytes; Apply live accepts at most ${MAX_SOURCE_BYTES} bytes per body`);
  }
  // file: {name, kind} as listed by the workspace. Returns {targets: [{target, source, name}]}.
  function prepare(file, text) {
    if (!file || typeof file.name !== 'string' || typeof text !== 'string') throw new TypeError('Invalid buffer');
    const name = file.name;
    if (/\.(?:patch|diff)$/i.test(name)) throw new Error('Patch files cannot be applied live; open the full code file instead');
    if (/\.(?:append|prepend)\.gml$/i.test(name))
      throw new Error('.append/.prepend fragments cannot be applied live: Apply live replaces the whole body, and the original code is not available to combine with');
    if (!/\.gml$/i.test(name)) throw new Error('Only .gml files can be applied live');
    const base = name.replace(/\.gml$/i, '');
    if (file.kind === 'object') {
      if (!/^gml_Object_/.test(base)) throw new Error('Object event files must be named gml_Object_<object>_<event>_<n>.gml');
      checkSize(base, text);
      return { targets: [{ target: base, source: text, name: base }] };
    }
    if (file.kind !== 'script') throw new Error('Only scripts and object events can be applied live');
    let decls;
    try { decls = declarations(text); }
    catch (error) {
      // No declaration at all: a pre-2.3 script body named after the file.
      if (!/^gml_GlobalScript_/.test(base) && !/(^|[^A-Za-z0-9_])function\s/.test(text)) {
        const target = `gml_Script_${base.replace(/^gml_Script_/, '')}`;
        checkSize(target, text);
        return { targets: [{ target, source: text, name: base }] };
      }
      throw error;
    }
    if (!decls.length) throw new Error('This script declares no functions; there is nothing to apply live');
    const seen = new Set();
    const targets = decls.map(d => {
      if (seen.has(d.name)) throw new Error(`Function ${d.name} is declared twice`);
      seen.add(d.name);
      const lineBreaks = text.slice(0, d.open).split('\n').length - 1;
      const source = '\n'.repeat(lineBreaks) + prologue(d.params) + text.slice(d.open + 1, d.close);
      const target = `gml_Script_${d.name}`;
      checkSize(target, source);
      return { target, source, name: d.name };
    });
    return { targets };
  }
  // "… around line 12, column 5" -> 12 (first error), or 0.
  function errorLine(message) {
    const m = /\bline (\d+)/i.exec(String(message || ''));
    return m ? Number(m[1]) : 0;
  }
  return { prepare, errorLine, MAX_SOURCE_BYTES };
}));
