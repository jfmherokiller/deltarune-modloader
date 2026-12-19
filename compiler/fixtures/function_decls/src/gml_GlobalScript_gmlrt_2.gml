function RtA(_v) constructor { v = _v; }
try {
var o = new RtA(5);
return string(o.v);
} catch (_e) { return "ERR " + string(_e.message); }
