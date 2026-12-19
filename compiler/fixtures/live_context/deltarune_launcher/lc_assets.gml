// Launcher (VM, GMS 2023) names: one asset of each kind, an audio group, a script call and a
// script used as a value.
var ids = [obj_ui_version, spr_heart, PLACE_CHAPTER_SELECT, snd_select, audiogroup_default, fnt_main];
var f = scr_is_switch_os;
var o = instance_find(obj_gamecontroller, 0);
return string(ids) + "|" + string(f) + "|" + string(scr_is_switch_os()) + "|" + string(strlen("live")) + "|" + string(o);
