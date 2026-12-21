var dx = keyboard_check(vk_right) - keyboard_check(vk_left);
x += dx * 4;
if (x > room_width)
    x = 0;
else if (x < 0)
    x = room_width;
global.fixture_steps += 1;
for (var i = 0; i < 3; i++)
{
    if (i == 1)
        continue;
    hits[i] = scr_fixture_add(i, 2);
}
