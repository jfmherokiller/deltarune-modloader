// LiveProbe (test fixture for LiveReplaceProbe): the game's own version of this event. It counts
// its runs (global.lp_draw_orig), calls lp_value from bytecode (global.lp_seen) and draws what
// that call returned. While the probe replaces this event, none of it runs.
if (!variable_global_exists("lp_draw_orig"))
    global.lp_draw_orig = 0;
global.lp_draw_orig += 1;
global.lp_seen = lp_value(3);
draw_set_color(c_yellow);
draw_text(x + 16, y + 4, "live probe: lp_value(3) = " + string(global.lp_seen));
draw_set_color(c_white);
