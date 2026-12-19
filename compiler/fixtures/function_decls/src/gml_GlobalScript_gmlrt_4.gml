try {
var s = { k: 5, get: function() { return k * 2; } };
return string(s.get());
} catch (_e) { return "ERR " + string(_e.message); }
