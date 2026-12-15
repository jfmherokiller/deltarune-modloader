// ReplaceProbe (test fixture for ReplaceDemo): calls the natively replaced scripts from
// bytecode every frame on the launcher's start screen and logs what they return.
if (!variable_global_exists("rp_frames"))
{
    global.rp_frames = 0;
    global.rp_bad = 0;
    global.rp_calls = 0;
    global.rp_double_bad = 0;
}
global.rp_frames++;
var _v0 = get_version();
for (var _i = 0; _i < 200; _i++)
{
    if (get_version() != _v0)
        global.rp_bad++;
    global.rp_calls++;
}
for (var _i = 0; _i < 40; _i++)
{
    if (rp_double(_i) != (_i * 2))
        global.rp_double_bad++;
}
var _sum = rp_sum(10);
// Abnormal exits (PostHookDemo nest=rp_throw,rp_exit): exception unwind and `exit`.
try { rp_throw(3); } catch (_e) { }
rp_exit(1);
rp_exit(0);
var _tri = 0;
for (var _i = 0; _i < 50; _i++)
    _tri += global.rp_obj.triple(_i);
// Visible check: the label's own text was built in Create, before plugins load; this line
// shows what get_version() returns now.
draw_set_color(c_yellow);
draw_text(x + 16, y + 4, "probe: get_version() = " + _v0 + ", rp_sum(10) = " + string(_sum));
draw_set_color(c_white);
if ((global.rp_frames % 60) == 1)
{
    var _f = file_text_open_append("replace_probe.log");
    file_text_write_string(_f, "frame " + string(global.rp_frames) + ": get_version() = " + _v0 + ", rp_sum(10) = " + string(_sum) + ", triple(0..49) summed = " + string(_tri) + ", get_version mismatches " + string(global.rp_bad) + " of " + string(global.rp_calls) + ", rp_double mismatches " + string(global.rp_double_bad));
    file_text_writeln(_f);
    file_text_close(_f);
}
