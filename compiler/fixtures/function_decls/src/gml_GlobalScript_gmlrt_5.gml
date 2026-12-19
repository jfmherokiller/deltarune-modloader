function rt_add(a, b) { return a + b; }
function rt_counter() { static n = 0; n += 1; return n; }
function RtVec(_x, _y) constructor {
    x = _x; y = _y;
    static len2 = function() { return x * x + y * y; };
}
var v = new RtVec(3, 4);
var w = new RtVec(1, 1);
var f = rt_add;
var s = { k: 5, get: function() { return k * 2; } };
rt_counter();
rt_counter();
var se = -1;
try { se = script_execute(rt_add, 2, 3); } catch (_e) { se = -2; }
return string(rt_add(2, 5) * 100 + v.len2()) + "|" + string(f(1, 1)) + "|" + string(rt_counter()) + "|"
    + string(s.get()) + "|" + string(se) + "|" + string(w.len2());
