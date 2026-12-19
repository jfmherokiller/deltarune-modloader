function rt_q(a) { return a * 2; }
try {
var f = rt_q;
return string(f(4));
} catch (_e) { return "ERR " + string(_e.message); }
