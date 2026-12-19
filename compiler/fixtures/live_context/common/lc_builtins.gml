// Built-ins, constants, ModHost's run-time built-ins, a declared function, a constructor, a struct
// method and the nullish operator: everything except game names.
function lc_add(a, b) { return a + b; }
function LcVec(_x, _y) constructor { x = _x; y = _y; static len2 = function() { return x * x + y * y; }; }
var v = new LcVec(3, 4);
var s = { k: 5, get: function() { return k * 2; } };
var d = modloader_data_dir("LiveContext");
var arr = [1, 2, 3];
array_push(arr, c_white, vk_enter, pi);
var n = undefined;
global.lc_value = (n ?? 7) + lc_add(1, 2) + v.len2() + s.get() + string_length(d) + array_length(arr);
return string(global.lc_value) + "|" + string(room_speed) + "|" + string(x);
