// CheatMenu "Win battle": why the current battle can't be won instantly ("" = it can).
// Called when the menu opens (every instance is deactivated while it is open, so controller
// instances must be looked up first) and again just before the win is applied.
//
// Refused:
// - outside a battle, after the win screen started, or outside the command menu (your turn).
//   The game reaches scr_wincombat at the end of a turn with no bullets or text running; the
//   command menu (myfight 0, mnfight 0) is the same clean state.
// - any enemy in scr_drcheat_nospare (can't be spared: the fight is meant to be survived or
//   ends by script, e.g. Ch1 Lancer 2/3, Ch2 Queen/Berdly/Sweet trio, Ch3 Tenna/Elnina+Lanino,
//   Ch4 Hammer/Sound of Justice/Titan, Ch5 Blue/Yellow).
// - any enemy or object in scr_drcheat_nowin (the fight has its own scripted ending: it sets
//   skipvictory or calls scr_wincombat itself, e.g. Ch1 Jevil/King, Ch2 Spamton NEO, Ch3
//   board-4 Tenna/TV turn-off, Ch4 Hammer/Jackenstein, Ch5 date, Yellow trial, Orange/Green, garden
//   enemy rush). Skipping those would skip story flags their ending sets. Full list: CheatMenu README.
function scr_drcheat_win_check()
{
    if (!variable_global_exists("monster") || !instance_exists(obj_battlecontroller))
        return "Not in a battle";
    if (obj_battlecontroller.victory != 0 || global.myfight == 7 || global.battleend)
        return "The battle is already won";
    if (global.myfight != 0 || global.mnfight != 0)
        return "Use it on your turn (command menu)";
    var _ns = scr_drcheat_nospare();
    var _nw = scr_drcheat_nowin();
    var _alive = 0;
    for (var _i = 0; _i < 3; _i++)
    {
        if (global.monster[_i] != 1)
            continue;
        _alive++;
        var _t = global.monstertype[_i];
        var _nm = (variable_global_exists("monstername") && is_string(global.monstername[_i]) && global.monstername[_i] != "") ? global.monstername[_i] : ("enemy " + string(_i + 1));
        for (var _k = 0; _k < array_length(_ns); _k++)
            if (_ns[_k] == _t)
                return "Scripted fight: " + _nm + " can't be spared";
        for (var _k = 0; _k < array_length(_nw.types); _k++)
            if (_nw.types[_k] == _t)
                return "Scripted fight: " + _nm + " has its own ending";
    }
    if (_alive == 0)
        return "No enemies left";
    for (var _k = 0; _k < array_length(_nw.objects); _k++)
    {
        var _o = (_nw.objects[_k] != "") ? asset_get_index(_nw.objects[_k]) : -1;
        if (_o >= 0 && instance_exists(_o))
            return "Scripted fight: the story ends this one";
    }
    return "";
}
