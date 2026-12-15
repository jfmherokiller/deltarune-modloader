// ReplaceProbe: test fixture for ReplaceDemo (gm::Replace), not a playable mod.
// rp_add is replaced natively by ReplaceDemo (add=rp_add); rp_sum recurses through it.
// rp_triple is called as a method bound to global.rp_obj (triple=rp_triple).
function rp_add(a, b)
{
    return a + b;
}

function rp_sum(n)
{
    if (n <= 0)
        return 0;
    return rp_add(n, rp_sum(n - 1));
}

function rp_triple(x)
{
    return x * 3;
}

function rp_double(x)
{
    return x * 2;
}

global.rp_obj = { rp_tag: 7 };
global.rp_obj.triple = method(global.rp_obj, rp_triple);
