function rt_s() { static n = 0; n += 1; return n; }
try {
return string(rt_s() * 10 + rt_s());
} catch (_e) { return "ERR " + string(_e.message); }
