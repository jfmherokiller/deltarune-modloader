function rt_p(a) { return a + 1; }
try {
return string(rt_p(1));
} catch (_e) { return "ERR " + string(_e.message); }
