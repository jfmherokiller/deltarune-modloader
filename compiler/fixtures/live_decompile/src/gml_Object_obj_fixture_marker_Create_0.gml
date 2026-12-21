data = { name: "marker", hp: 3 };
items = [1, 2, "three"];
thing = new FixtureCtor(21);
try
{
    result = thing.twice();
}
catch (e)
{
    show_debug_message(e.message);
}
var cb = function(n)
{
    return n + 1;
};
counter = cb(1);
var f = scr_fixture_log;
f("callback");
instance_create_depth(x, y, 0, obj_fixture_player);
sprite_index = spr_fixture_icon;
audio_play_sound(snd_fixture_beep, 1, false);
while (counter < 5)
    counter++;
do
    counter--;
until (counter <= 0);
repeat (2)
    counter += 2;
