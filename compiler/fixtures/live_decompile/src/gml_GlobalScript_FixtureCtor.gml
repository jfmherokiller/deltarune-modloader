function FixtureCtor(value) constructor
{
    self.value = value;
    static twice = function()
    {
        return value * 2;
    };
}
