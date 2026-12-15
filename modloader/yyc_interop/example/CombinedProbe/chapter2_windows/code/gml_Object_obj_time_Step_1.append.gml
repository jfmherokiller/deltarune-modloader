// CombinedProbe (test fixture for CombinedHooksDemo), appended to obj_time's step in Chapter 2.
// Not a playable mod.
//  - Calls the recursive rp_sum(10) once per frame (rp_probe script from example/ReplaceProbe,
//    copied next to this file) and counts wrong results. CombinedHooksDemo hooks rp_sum and
//    replaces rp_add, which rp_sum recurses through; the result must stay 55.
//  - F8 in the overworld starts encounter 56 (3 Swatchlings), so a test run can reach a battle
//    without walking to one.
//  - Writes a line to combined_probe.log in the save folder every 300 frames.
if (!variable_global_exists("cp_frames"))
{
    global.cp_frames = 0;
    global.cp_bad = 0;
}
global.cp_frames++;
if (rp_sum(10) != 55)
    global.cp_bad++;
if (keyboard_check_pressed(vk_f8) && !instance_exists(obj_battlecontroller) && instance_exists(obj_mainchara))
    scr_battle(56, 0, 0, 0, 0);
if ((global.cp_frames % 300) == 0)
{
    var _f = file_text_open_append("combined_probe.log");
    file_text_write_string(_f, "frame " + string(global.cp_frames) + ": rp_sum(10) wrong " + string(global.cp_bad) + " times, room " + room_get_name(room) + ", battle " + string(instance_exists(obj_battlecontroller)));
    file_text_writeln(_f);
    file_text_close(_f);
}
