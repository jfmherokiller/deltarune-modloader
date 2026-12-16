// Live Tier B write fixture (editor/tests/live/README.md): disposable write targets + a GML-side observer.
// Install only for testing; it changes nothing the game saves.
if (!variable_global_exists("tierb_real"))
{
    global.tierb_real = 1.5;
    // The VM has no int32 cast; buffer_peek(buffer_s32) is one of the few sources of VALUE_INT32.
    var _b = buffer_create(4, buffer_fixed, 1);
    buffer_write(_b, buffer_s32, 123456);
    global.tierb_i32 = buffer_peek(_b, 0, buffer_s32);
    buffer_delete(_b);
    global.tierb_i64 = int64(9000000000);
    global.tierb_bool = true;
    global.tierb_str = "hello";
    global.tierb_hits = 0;
    global.tierb_kill = false;
    global.tierb_inst = -4;
}
// A disposable instance: created when missing, destroyed when a Tier B write sets tierb_kill.
if (!global.tierb_kill && !instance_exists(global.tierb_inst) && instance_exists(obj_mainchara))
{
    global.tierb_inst = instance_create(0, 0, obj_marker);
    global.tierb_inst.tierb_val = 42;
    var _b = buffer_create(4, buffer_fixed, 1);
    buffer_write(_b, buffer_s32, -5);
    global.tierb_inst.tierb_i32 = buffer_peek(_b, 0, buffer_s32);
    buffer_delete(_b);
    global.tierb_inst.tierb_i64 = int64(-9000000000);
    global.tierb_inst.tierb_bool = false;
    global.tierb_inst.tierb_str = "inst";
}
// What bytecode sees on the disposable instance.
if (instance_exists(global.tierb_inst))
    with (global.tierb_inst) global.tierb_obsi = typeof(tierb_val) + "=" + string(tierb_val) + " " + typeof(tierb_i32) + "=" + string(tierb_i32) + " " + typeof(tierb_i64) + "=" + string(tierb_i64) + " " + typeof(tierb_bool) + "=" + string(tierb_bool) + " " + typeof(tierb_str) + "=" + tierb_str;
if (global.tierb_kill && instance_exists(global.tierb_inst))
{
    with (global.tierb_inst) instance_destroy();
    global.tierb_inst = -4;
}
// What bytecode sees this step (type and value), so a write is proven observed by GML, not just readback.
global.tierb_obs = typeof(global.tierb_real) + "=" + string(global.tierb_real) + " " + typeof(global.tierb_i32) + "=" + string(global.tierb_i32) + " " + typeof(global.tierb_i64) + "=" + string(global.tierb_i64) + " " + typeof(global.tierb_bool) + "=" + string(global.tierb_bool) + " " + typeof(global.tierb_str) + "=" + global.tierb_str;
global.tierb_hits += 1;
