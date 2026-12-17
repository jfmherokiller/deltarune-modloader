// LiveProbe: test fixture for LiveReplaceProbe (live replacement, ROADMAP 42), not a playable mod.
// lp_value is the script the probe replaces with linked code; obj_ui_version's Draw event (the
// append next to this file) is the event it replaces.
function lp_value(n)
{
    return n * 2 + 1;
}
