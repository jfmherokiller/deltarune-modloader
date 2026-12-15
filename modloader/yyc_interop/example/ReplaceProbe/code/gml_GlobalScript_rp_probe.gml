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

// Abnormal exits for PostHookDemo's pairing check (nest=rp_throw,rp_exit): rp_throw recurses
// n deep and throws from the innermost frame, so its frames are discarded by the exception
// unwind (no post-hook); rp_exit leaves through `exit` when x > 0 (post-hook sees undefined).
function rp_throw(n)
{
    if (n <= 0)
        throw "rp_throw";
    return rp_throw(n - 1) + 1;
}

function rp_exit(x)
{
    if (x > 0)
        exit;
    return x;
}

global.rp_obj = { rp_tag: 7 };
global.rp_obj.triple = method(global.rp_obj, rp_triple);
