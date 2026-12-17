# yyc_interop

Call and hook GML scripts by name from a YYToolkit v5 plugin. This is the interop layer
of the toolchain described in `docs/yyc_il2cpp.md`. All headers are header-only:

| Header | Runner | What |
|---|---|---|
| `include/script_hooks.hpp` | VM and YYC | `gm::Observe`, `gm::Redirect`, `gm::AddPostHook` and `gm::Replace` by name; picks the backend at run time |
| `include/yyc_interop.hpp` | YYC | registry of compiled scripts/events, `CallScript`, inline detours |
| `include/vm_hooks.hpp` | VM | observers and redirects on the interpreter's script calls |

## script_hooks.hpp (both runners)

```cpp
gm::Init(module, yytk);                  // once, on the game thread
gm::Observe("scr_foo", fn, user);        // fn(const gm::CallInfo&, void*) before each call
gm::Observe("", fn, user);               // every script call (VM only)
gm::Redirect("scr_foo", "scr_bar");      // calls of scr_foo run scr_bar
gm::AddPostHook("scr_foo", post, user);  // post(const gm::ScriptCall&, RValue& result, void*)
gm::Replace("scr_foo", fn, user);        // bool fn(const gm::ScriptCall&, RValue& result, void*)
gm::Unreplace("scr_foo", fn, user);
```

### Native replacement (`gm::Replace`)

A replacement runs instead of the script's body on every call, from bytecode and from native
code (`script_execute` called by a built-in or by a plugin through `CallBuiltin`):

```cpp
// handles the call: sets result, returns true
static bool Version(const gm::ScriptCall& call, RValue& result, void*)
{
    result = RValue("v23 C++");
    return true;
}
gm::Replace("get_version", Version);

// or with a lambda; the handle owns it
auto* h = gm::ReplaceWith("rp_add", [](const gm::ScriptCall& c) {
    return RValue(c.Arg(0)->ToDouble() + c.Arg(1)->ToDouble());
});
gm::Unreplace(h);                       // the body runs again from the next call
```

`ScriptCall` has `self`/`other` (a method's bound self), `argc` and `Arg(i)`.

Order for one call:
1. Observers. They always fire and cannot cancel.
2. Replacements, newest first. Each one either handles the call (returns true) or declines it
   (returns false); a declined call goes to the next older replacement.
3. The body, only if every replacement declined.
4. Post-hooks. They see the result, whether a replacement or the body produced it.

When several mods replace the same script, all of them stay registered and are asked newest
first. Registering on a script that already has a replacement logs a warning to
`mods/data/GmScriptHooks/logs/GmScriptHooks.log`.

To skip a call only sometimes, register a replacement that declines the calls it does not
want. A redirect is applied before replacements.

On VM, a replaced call from bytecode still gets a real frame. The hook points it at a
one-instruction `ret.v` stub, and the `ret` detour pushes the C++ result. The runner then pops
the frame and frees the locals and arguments itself, so the VM stack stays balanced.
Native entries go through a detour on `VM::Exec`. Details: the `vm_hooks.hpp` header comment.

GML source compiled at run time can be a replacement too: `gmlrt::ApplyLive("scr_foo", source,
err)` (`modloader/include/gml_runtime.hpp`, ROADMAP 42) registers a `gm::Replace` replacement
that runs the linked code as the body, so the same rules apply to it.

`example/ReplaceDemo.cpp` (`ReplaceDemo.dll`) with the `example/ReplaceProbe` loose mod
(copy it to `mods/ReplaceProbe/`) tests all of this on the DELTARUNE launcher. It uses these
`replace_demo.ini` settings: `version=get_version`, `chain=rp_double`, `add=rp_add`,
`triple=rp_triple`, `stress=20000`, `unreplace=500`. The option list is at the top of the
source. Results are in `docs/ROADMAP.md`, framework task 2.

`example/PostHookDemo.cpp` (`PostHookDemo.dll`, options in `post_hook_demo.ini`) tests
post-hooks with the same fixture: `log=get_version`, `replace=get_version=PostHook v99`,
`nest=rp_sum,rp_add` (recursion), `nest=rp_throw,rp_exit` (exception unwind and `exit`),
`pairall=1`, `selfremove=rp_triple`. Results are in `docs/ROADMAP.md`, framework task 1.

`CallInfo` gives the script name, `self`, `other` and the argument count. `gm::Init` asks
the built-in `code_is_compiled()` which runner it is in.

### Using pre-hooks, replacements and post-hooks together

All three can sit on one script, from one plugin or from several:

```cpp
#include <script_hooks.hpp>

static void Before(const gm::CallInfo& call, void*)              // 1. always runs
{
    // call.name, call.self, call.argc, call.depth (VM)
}

static bool Instead(const gm::ScriptCall& call, RValue& result, void*)   // 2. may handle it
{
    RValue* a = call.Arg(0);
    if (!a || a->m_Kind != VALUE_REAL)
        return false;                       // decline: the GML body runs
    result = RValue(a->ToDouble() * 2);
    return true;                            // handled: the body does not run
}

static void After(const gm::ScriptCall& call, RValue& result, void*)    // 3. sees either result
{
    if (result.m_Kind == VALUE_UNDEFINED)
        result = RValue(0.0);               // assigning replaces what the caller receives
}

// once, on the game thread (e.g. the first EVENT_OBJECT_CALL)
gm::Init(module, yytk);
gm::Observe("scr_foo", Before);
gm::Replace("scr_foo", Instead);
gm::AddPostHook("scr_foo", After);
```

**Order for one call:** redirect (picks the script that runs) → observers (pre) →
replacements, newest first → the GML body, only if every replacement declined → post-hooks.
Pre- and post-hook of one call pair up under recursion; on VM both carry the same `depth`.

**Names:** pass the function name (`"scr_foo"`) or the runner name (`"gml_Script_scr_foo"`). A
bare name means the function. In GM 2.3+ a script file `scr_foo.gml` that defines
`function scr_foo()` has two scripts: `scr_foo` (the file's top-level code, run once at start)
and `gml_Script_scr_foo` (the function that calls reach). Before this rule, `gm::Observe("i_ex")`
on DELTARUNE Chapter 2 hooked the file's code and never fired.

**Several mods on one script:**

| Mechanism | Several registrations | Who wins |
|---|---|---|
| `Observe` | all run, in registration order (plugin load order) | nobody: observers cannot cancel or change anything |
| `AddPostHook` | all run, in registration order; VM post-hooks of every script (`""`) first | each sees the value left by the one before; the last assignment reaches the caller |
| `Replace` | a chain, newest first | the first one that returns true; declines pass the call on, the body runs if all decline. Adding to an already replaced script logs a warning |
| `Redirect` | one per script | the last registration replaces the earlier one, with a warning |

Warnings go to `mods/data/GmScriptHooks/logs/GmScriptHooks.log` and OutputDebugString. To
coexist, replace narrowly: decline every call you do not need to change, and prefer a
post-hook when only the result has to change. The hooks are shared per process through the
Aurie interface `GmScriptHooks` (interface 1.2); a plugin built against 1.2 gets
`AURIE_NOT_IMPLEMENTED` from `AddPostHook`/`Replace` when an older plugin owns the hooks.

**What each mechanism sees on VM:**
- calls from bytecode: observers, replacements, post-hooks;
- calls entered from native code (`script_execute` from a built-in or from a plugin's
  `CallBuiltin`): only for a script that has a replacement. Its observers fire, then the
  replacements; post-hooks fire if a replacement handled the call, not if the body ran. An
  unreplaced script entered from native code fires nothing;
- frames discarded by a GML exception: the pre-hook fired, the post-hook does not.

### Example: `example/CombinedHooksDemo.cpp` (all three together)

`CombinedHooksDemo.dll` exercises the three mechanisms together on DELTARUNE Chapter 2 during
normal play. With the `example/CombinedProbe` loose mod (see its README) it registers:
- pre + post on `stringsetloc`, `msgsetloc`, `scr_speaker` (dialogue), `scr_battle`,
  `scr_damage`, `scr_heal` (battle), with a pairing check;
- a native replacement of `i_ex` (the game's `x > 0 && instance_exists(x)`, called every
  frame), plus an observer and a post-hook on it. Every 64th handled call re-enters `i_ex`
  from C++ through `script_execute` while its own call is open; the re-entrant call declines,
  so the GML body runs and its result is compared with the C++ one;
- recursion: pre + post on the fixture's recursive `rp_sum`, and observer, replacement and
  post-hook on `rp_add`, which it recurses through.

It also checks at every frame boundary that no post-hook record is left pending, and logs
frame times (`hooks=0` measures a baseline with nothing registered). Options are at the top
of the source; results are in `docs/ROADMAP.md`, "Done (2026-12-15)".

### Backends

- **YYC backend.** Observers are detours on the compiled function, drawn from a pool of 64
  thunks. A redirect detours the script's entry to the replacement.
- **VM backend.** One hook on the interpreter's frame-push routine. Observers then fire
  for observed scripts, and a redirect swaps the `CScript*` the frame is built for.

On both runners, a redirected call fires the replacement's observers.

### Limits

- On VM, observers run before the callee starts; post-hooks (`ret`/`exit` detours) see its end.
- On VM, a redirect cannot change arguments; a replacement can (it reads `Arg(i)` and decides
  the result).
- On YYC, observe-all is not offered: it would mean detouring all of the game's compiled
  scripts.
- For full pre/post control on YYC, use `yyc::Hook`.
- Object events are not covered on either runner. They run through `Code_Execute`, and
  YYToolkit's `EVENT_OBJECT_CALL` already handles them.

## vm_hooks.hpp (VM)

Script calls on a VM runner never pass through `Code_Execute`. The interpreter's call
handler (DoCall) builds a new frame with an internal routine instead:

```
RValue* VM_PushFrame(CScript*, int argc, RValue* sp, VMExec*, YYObjectBase* locals)
```

The interpreter then keeps running in the same loop. Every bytecode script call reaches
that routine: `call.i`, method calls, `script_execute`. The routine is located at run time
as the only function that references the runner's trace string `"script call = %s\n"`. It
is not found by address. `RE/10_vm_and_scripts.md` covers the reverse engineering.

`self`/`other` are read at `VMExec+0x28`/`+0x30`. Those are the offsets DoCall itself
uses in DELTARUNE (GM 2024.x).

## yyc_interop.hpp (YYC)

- `yyc::Functions().Init(yytk)` builds a name → address map of every compiled script and
  object event. It reads the runner's own `YYGMLFuncs` table, which it locates by following
  any `CScript::m_Functions` pointer. No fixed addresses are involved, so a mod survives game
  updates as long as the GML names it uses still exist.
- `yyc::CallScript("name", self, other, result, {args...})` calls a script directly.
- `yyc::Hook(module, "name", detour, &original)` installs an inline detour (Aurie
  `MmCreateHook`) on a script (`"loc"` or `"gml_Script_loc"`) or an event
  (`"gml_Object_oGUI_Step_0"`). YYC scripts call each other with direct `call`s, so only an
  entry detour sees every call.

Signatures: every script is
`RValue& (CInstance* self, CInstance* other, RValue& result, int argc, RValue** argv)`, and every
event is `void (CInstance* self, CInstance* other)`.

Initialise from the game thread once the game is running, e.g. in the first
`EVENT_OBJECT_CALL` callback. Do not keep `RValue`s in static storage: their constructor
calls into YYTK during CRT init, which fails under Wine.

## Example: `example/ScriptHookDemo.cpp` → `ScriptHookDemo.dll` (both runners)

The same DLL runs on both runner types:

- On VM it counts every script call for 600 frames and logs the most-called scripts.
- It observes the script named by `watch=` and redirects the one named by `redirect=from=to`.
  Both options go in `[demo]` of `script_hook_demo.ini` next to the exe.
- It logs to `script_hook_demo.log`.

Verified on 2026-11-08:

| Game | Runner | Frame-push routine | Result |
|---|---|---|---|
| DELTARUNE launcher, Proton | VM | found at exe+0x1CF3F0, the address IDA shows; 237 scripts | ~5300 calls per 600 frames over 15 scripts |
| Dwarf Eats Mountain, Wine | YYC | found at exe+0xEF1350 | 0 calls, as expected: compiled scripts never use it; `gm::Observe("loc")` used the YYC backend and saw ~4200 calls |

The redirect test on the DELTARUNE launcher swapped the version label's anonymous function
(`gml_Script_anon_..._obj_ui_version_Create_0_533_...`) for `scr_is_switch_os`:
- the bottom-left "DELTARUNE v23" text is drawn almost black, where it is normally grey
  (checked with `screen_save` screenshots);
- the replacement's observer count rose by exactly the redirected calls.

Note: `screenshot=1` (`screen_save`) writes the PNG but then ends the DELTARUNE process
under Proton. The same call works on Dwarf Eats Mountain. The cause is not known yet.

## Example: `example/HookDemo.cpp` → `YYCHookDemo.dll`

Built for Dwarf Eats Mountain 1.1.0. Build it with `build.sh` (or `build.bat`, which has not
been run on Windows), copy it to `mods/aurie/`, and read `yyc_hook_demo.log` next to the exe.

Verified under Wine (runner 2024.14.4.268):

- The registry finds 5917 compiled scripts/events, and both hooks install.
- The `loc` detour sees about 7 calls per frame, from 7 call sites in the game's code. All of
  them are inside compiled GML (`gml_Object_oGUI_Step_0`, `gml_Object_oGUI_Draw_64`, and
  closures inside them), so the direct calls are intercepted.
- The `gml_Object_oGUI_Step_0` detour runs once per frame.
- `yyc::CallScript("getPriestCount")` and YYTK's `CallGameScript` return the same value.
- With `YYC_DEMO_TAG=1`, every localised string the game draws on screen gets a `MOD `
  prefix (the HUD labels, the tutorial header and the tutorial body). The demo checks this
  with the engine's own `screen_save`.

  Square brackets would not show: the game renders text with Scribble, which reads `[...]`
  as a formatting tag.
