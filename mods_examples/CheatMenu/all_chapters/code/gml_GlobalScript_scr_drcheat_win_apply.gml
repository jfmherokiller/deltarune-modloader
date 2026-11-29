// CheatMenu "Win battle": end the current battle as a win, the way the game's own SPARE does.
// Run one step after the menu closes, so every instance is active again.
//
// For each enemy still standing it runs that enemy's own SPARE event (event_user(10), what
// scr_spare and the SPARE command call): spare animation, scr_recruit (Ch2+: +1 recruit
// progress), scr_monsterdefeat (its EXP/D$ go to the pot, flag[51+i] = 2 "spared", spare
// counter flag[41], flag[50] battle result; Ch5 also the encounter flag in flag[54]), and any
// enemy-specific spare code. Then scr_wincombat, called as obj_battlecontroller like the game
// does, sets victory: the controller's normal win screen adds tension bonus and gear modifiers to
// the D$ pot, pays global.gold / global.xp, revives downed members at 1/8 HP, prints "You won!"
// and returns to the overworld. For a multi-wave encounter (flag[60] set) it starts the next
// wave instead, exactly as a natural win of the wave would.
function scr_drcheat_win_apply()
{
    if (scr_drcheat_win_check() != "")
        return 0;
    for (var _i = 0; _i < 3; _i++)
    {
        if (global.monster[_i] == 1 && instance_exists(global.monsterinstance[_i]))
            with (global.monsterinstance[_i])
                event_user(10);
    }
    with (obj_battlecontroller)
        scr_wincombat();
    return 1;
}
