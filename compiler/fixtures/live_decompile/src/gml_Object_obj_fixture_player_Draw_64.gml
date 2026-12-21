draw_text(16, 16, "Steps: " + string(global.fixture_steps));
draw_text(16, 32, "quote \" backslash \\ tab\tnewline\nend");
var label = global.fixture_steps > 10 ? "many" : "few";
switch (label)
{
    case "many":
        draw_set_color(c_red);
        break;
    case "few":
        draw_set_color(c_white);
        break;
    default:
        exit;
}
