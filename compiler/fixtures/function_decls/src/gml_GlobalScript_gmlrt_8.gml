function rt_throw(m) { throw m; }
var r = "none";
try { rt_throw("boom"); } catch (_e) { r = _e; }
return r;
