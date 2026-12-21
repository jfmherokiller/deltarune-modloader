function scr_fixture_add(a, b)
{
    var total = a + b;
    with (obj_fixture_marker)
        total += 1;
    return total;
}

function scr_fixture_log(message)
{
    show_debug_message("fixture: " + string(message));
}
