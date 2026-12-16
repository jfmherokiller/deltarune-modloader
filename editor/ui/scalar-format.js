'use strict';
// Tier B scalar edit rules shared by the renderer (inline validation) and the main process
// (authoritative check before anything reaches the game). Mirrors ScalarWrite.cpp; the runner
// side validates again and is the final authority. Loaded as a classic script in the renderer
// (window.RunnerScalar) and with require() in Node.
(function (root, factory) {
  const api = factory();
  if (typeof module === 'object' && module.exports) module.exports = api;
  else root.RunnerScalar = api;
}(typeof self !== 'undefined' ? self : this, function () {
  const TYPES = ['real', 'int32', 'int64', 'bool', 'string'];
  const MAX_STRING_BYTES = 511;
  const RANGE = { int32: [-(2n ** 31n), 2n ** 31n - 1n], int64: [-(2n ** 63n), 2n ** 63n - 1n] };
  const utf8Bytes = text => new TextEncoder().encode(text).length;
  const wellFormed = text => typeof text.isWellFormed === 'function' ? text.isWellFormed() : !/[\ud800-\udfff]/.test(text.replace(/[\ud800-\udbff][\udc00-\udfff]/g, ''));
  // Returns null when `text` is a valid new value for a field of `type`, else a message.
  function validate(type, text) {
    if (typeof text !== 'string') return 'Value must be text';
    switch (type) {
      case 'real':
        if (!/^-?(?:[0-9]+\.?[0-9]*|\.[0-9]+)(?:[eE][-+]?[0-9]+)?$/.test(text) || text.length > 64 || !Number.isFinite(Number(text)))
          return 'Expected a finite decimal number';
        return null;
      case 'int32': case 'int64': {
        if (!/^-?[0-9]{1,20}$/.test(text)) return type === 'int32' ? 'Expected a whole number from -2147483648 to 2147483647' : 'Expected a whole number in the int64 range';
        const n = BigInt(text), [low, high] = RANGE[type];
        return n < low || n > high ? (type === 'int32' ? 'Expected a whole number from -2147483648 to 2147483647' : 'Expected a whole number in the int64 range') : null;
      }
      case 'bool': return text === 'true' || text === 'false' ? null : 'Expected true or false';
      case 'string':
        if (text.includes('\0') || !wellFormed(text)) return 'String must be valid UTF-8 without NUL';
        return utf8Bytes(text) > MAX_STRING_BYTES ? `String is too long (${MAX_STRING_BYTES} bytes maximum)` : null;
      default: return 'Type is read-only';
    }
  }
  const writableType = type => TYPES.includes(type);
  return { TYPES, MAX_STRING_BYTES, validate, writableType };
}));
