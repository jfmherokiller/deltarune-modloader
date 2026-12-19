# Runtime compiler (YYToolkit), design and spike status

Goal: compile GML inside a running GameMaker VM game and swap the code in memory, without
rebuilding data.win or restarting. This should work for any VM-runner game, not only DELTARUNE,
and could later live in YYToolkit.

## Pieces

1. **Hosting the compiler in the process** (done, verified). `../modloader/gml_runtime/source/ClrHost.cpp`
   loads the `hostfxr` that ships with the self-contained `mods/tools/compiler` build and calls
   `[UnmanagedCallersOnly]` methods. It needs no global .NET install, and the same files serve
   the CLI. Pitfalls:
   - The app dir must be an absolute path. A relative one fails with `0x80008083`, because
     hostpolicy is not found.
   - Trimming disables native hosting. `0x800080a7` is fixed by
     `_EnableConsumingManagedCodeFromNativeHosting=true` in the csproj.
   - Measured with `clrhost-test`, Linux native, Ch1: runtime up in 22 ms, first compile 303 ms
     (includes the data.win load), next compiles 6 ms.
   - Measured under Wine, Ch4: runtime up in 69 ms, first compile 1.2 s, next compiles 35 ms.
2. **Game context** (done, ROADMAP 44). The compiler takes every name from the running game:
   `RuntimeExports.SetLiveContext` + `CompileLive` with Underanalyzer's `IGameContext`
   implemented over runner lookups (`compiler/GmlObjectCompiler/LiveContext.cs`), so names that
   only loose mods or plugins add compile and asset ids are the runtime ones. Only the code
   generation profile (GameMaker version and a few data.win-wide flags) comes from the data.win,
   read once and cached. See "Live compile context" below. `RuntimeExports.CompileObject`, which
   compiles against the data.win on disk (VM or YYC; `ObjectCompiler.PrepareContext` adds YYC's
   missing chunks), stays as the fallback for older compilers and `GMLRT_CONTEXT=datawin`.
3. **Linking and running** (done on VM and YYC). The runner rewrites bytecode operands while it
   loads the CODE chunk: variable and function references become runtime ids. String indices
   are not rewritten. The rules are in "Load-time operand fixup" below, and
   `tools/bytecode_fixup.py` implements them offline. Compiled snippets get the same fixup at run
   time from `modloader/include/gmlo_link.hpp` (`gmlo::Linker`), which resolves every name
   against the live runner, wraps the code in a hand-built `CCode` and runs it through YYTK
   `ExecuteCodeObject`. See "Linking and running compiled GML" below (API) and the per-runner
   sections. Replacing an existing script's code (pointing `CCode->m_VmInstance` at a linked
   buffer) is not done yet (ROADMAP 42).
4. **One entry point** (done on VM and YYC). `modloader/include/gml_runtime.hpp`,
   `gmlrt::CompileAndRun(source, self, result, err)`, ties 1–3 together. See "Runtime GML
   API" below.

## Runtime GML API (ROADMAP 4, 41 and 46, final architecture)

```cpp
#include <gml_runtime.hpp>              // modloader/include; pulls in gmlo_link.hpp
// once (ModuleInitialize or later): attach to the process's runtime, or create it. The creator
// starts the CLR (compiler in mods/tools/compiler) and loads the compile context on a worker thread.
gmlrt::Init(module, yytk);
// game thread (a YYTK callback), once gmlrt::CompilerState() == gmlrt::CompilerReady:
RValue result; std::string err;
if (!gmlrt::CompileAndRun("global.n += 1; return x;", self, result, err)) log(err);
```

One runtime per game process (ROADMAP 46): the first plugin whose `gmlrt::Init` runs creates it
and publishes it as the Aurie interface `GmlRuntime` (like `GmScriptHooks`); every later plugin
attaches. The runtime owns what must exist once: the CLR (hostfxr cannot host a second one in a
process), the `gmlo::Linker` with its link cache and the runner string table it appends to, and
the compile cache. `gml_runtime.hpp` is the client (the interface `GmlRuntimeInterface` plus
`gmlrt::` wrappers); the implementation is `modloader/gml_runtime/source/GmlRuntime.cpp` and
`ClrHost.cpp`, compiled into every user so that whichever loads first can own it
(`modloader/gml_runtime/README.md`).

```
GML source ──CompileLive (managed, in-process)──> .gmlo text ──gmlo::Parse──> gmlo::Object
   │ Underanalyzer via UndertaleModLib; names from the live runner (LiveLookup callback),
   │ code generation profile from the data.win (cached); CompileObject = data.win context
   ▼
gmlo::Linker::Link (live runner tables, YYTK) ──> gmlo::Linked { CCode, VMBuffer, bytecode }
   │ var: GetBuiltinVariableIndex / GetVariableSlot   func: GetNamedRoutineIndex
   │ string: RunnerStrings (existing index, or appended to the runner's table)
   │ YYC only (IsYYCRunner): call.i <script> -> script_execute, branches fixed up
   ▼
gmlo::Linker::Run ──YYTK ExecuteCodeObject──> the runner's Code_Execute -> VM::Exec, SEH-guarded
```

| Stage | Code | Thread | Runner-specific |
|---|---|---|---|
| compile | `RuntimeExports.CompileLive` (`compiler/LooseModCompiler/RuntimeExports.cs`), which compiles `compiler/GmlObjectCompiler/GmlObject.cs` and `LiveContext.cs` into the shipped compiler; the `GmlObjectCompiler` CLI uses the same files | game thread (asset lookups call `asset_get_index`; locked) | the profile says VM or YYC; with `CompileObject`, a YYC data.win gets empty `CODE`/`VARI`/`FUNC` and script declarations (`PrepareContext`) |
| link | `gmlo::Linker` (`modloader/include/gmlo_link.hpp`) | game | script-call lowering on YYC, chosen at run time by `IsYYCRunner`; every id is looked up live, so built-in indices that differ per runner version (`room_speed` 136 vs 139) need no table |
| run | `gmlo::Linker::Run` | game | none: the `CCode`/`VMBuffer` layout is the same on both (sections below) |
| API | `gmlrt::` (`modloader/include/gml_runtime.hpp`), one shared runtime per process | game (`Init`, `CompileObject`, compiler state: any) | none |

Functions: `CompileAndRun(source, self, result, err[, other])`; `Compile(source, err[, name])` →
`gmlo::Linked*` (compile + link, cached by source text and name); `Run(linked, self, other, result,
err)`; `Load(gmloText, err)` for prebuilt `.gmlo` files; `CompileObject` (compile only, any
thread); `CompilerState()`/`CompilerInfo()`; `ManagedFunction(type, method, err)` (another export
of the hosted CLR); `GetStats()`; `OwnsRuntime()`; `IsYYC()`; `Ready(err)` (false on a YYToolkit
without `ExecuteCodeObject`). A `null` `self` runs as the global instance. The first compile of a
snippet takes 10–35 ms on the game thread; running it again only costs the run, also when another
plugin compiled it.

Shared-runtime test (ROADMAP 46, 2026-12-15): RunnerCompiler (link plan
`compiler/fixtures/runtime_gml/link_shared.txt`) and the test plugin GmlRuntimeProbe
(`modloader/gml_runtime/tests`) in one game. On the DELTARUNE launcher (VM, Proton) the probe
loaded first and created the runtime; on Dwarf Eats Mountain (YYC, Wine 11.23) RunnerCompiler did
(the probe renamed `zzGmlRuntimeProbe.dll`). Both times the other plugin attached, the process had
one `coreclr.dll`/`hostfxr.dll`, all checks passed (RunnerCompiler 6/6, probe 0 failures), and
`return 6 * 7;` compiled by one plugin was a compile-cache hit for the other. Logs:
`compiler/fixtures/runtime_gml/logs/shared_*`, checked by `test_gml_runtime.py`.

### Live replacement (ROADMAP 42, interface 1.1)

```cpp
int id = gmlrt::ApplyLive("scr_foo", "return argument0 * 10;", err);    // compile + replace
int ev = gmlrt::ApplyLive("gml_Object_obj_foo_Step_0", "x += 1;", err);
gmlrt::RevertLive(id, err);                                             // undo, any order
// also: ReplaceLive(target, linked, err), RunScript(linked, self, other, argc, args, result, err),
// GetLiveStats()
```

An existing script or code entry runs linked code instead of its own until it is reverted (the
editor's Apply live, ROADMAP 16). One mechanism per kind of target, no second hook layer:

- **Scripts** (`scr_foo`, `gml_Script_scr_foo`) are a `gm::Replace` replacement
  (`script_hooks.hpp`, ROADMAP 2) whose callback runs the linked code. Calls from bytecode
  (the stub frame), from native code (`VM::Exec` detour) and, on YYC, from compiled code (entry
  detour) are covered by that layer, and its rules apply: chain newest-first, observers before,
  post-hooks after, a warning in `GmScriptHooks.log` for a second replacement of one script.
- The callback runs the code as the function's body with **`VM::Exec(code, self, other, result,
  locals = null, argc, args, 0, 0)`**, the runner's own native → VM entry (what `script_execute`
  uses), on both runner kinds. `VM::Exec` copies the arguments onto its own VM stack, pads them
  with `undefined` up to the code's argument count (`CCode+0xA4`), creates a locals object, and
  copies the arguments back when the code returns. `Code_Execute` (`ExecuteCodeObject`) would
  instead pass the interpreter's current `g_VMArgs`/`g_VMArgCount`. On YYC the callee receives
  `RValue**`; the callback moves the values into a row and back bit for bit, so ownership stays
  with the caller. `argument0` (tested), `argument[i]` and `argument_count` read that array;
  `return` gives the call's result; without one the result stays `undefined`.
- **Code entries** (any other `gml_*` name: object events, `gml_GlobalScript_*`) are patched in
  place. The entry's `CCode` is found by name in the runner's CCode list (`runner_file_io.hpp`,
  `ResolveCodeListHead`; 285 entries on the DELTARUNE launcher, 418 in Dwarf Eats Mountain), and
  `+0x68` VMBuffer, `+0x70` debug info (null), `+0x90` compiled function (null, so YYC's
  `Code_Execute` takes the VM path), `+0x9C` entry offset (0), `+0xA0` locals and `+0xA4`
  arguments are pointed at the linked object. Revert writes back the saved values. A running
  `VMExec` holds its own copies of these fields and frame records keep the caller's VMBuffer, so
  patching while the entry is on the stack is safe.
- **Stacking.** Several live replacements of one target stack; the newest runs, reverting any
  one leaves the newest remaining one (or the original). Script stacks are the `gm::Replace`
  chain; code entries keep their own stack in the runtime. The runtime owns all of it, so any
  plugin can revert in any order.
- Linked code is never freed; applying the same source again is a compile-cache hit and links
  nothing. Reverted entries are reused.

Test (2026-12-17): `modloader/gml_runtime/tests/LiveReplaceProbe.cpp`, one DLL for both runners.
It stacks two replacements of a script and of an event (reverted newest-first and oldest-first),
then runs 100 cycles of apply script → check → revert → check → apply event → check → revert →
check, one step per frame:

| Runner | Game, target | Result |
|---|---|---|
| VM | DELTARUNE launcher (Proton CachyOS 11) with the `tests/LiveProbe` loose mod: `lp_value(n)` = `n*2+1` and `obj_ui_version` Draw | 1029 checks, 0 failures. `lp_value(3)` = 30 while applied, 7 after each revert, both from C++ (`script_execute`, native path) and from the game's own bytecode call; 100 bytecode + 104 native replaced calls, 0 orphan stubs, 0 stale records. The event ran the linked code (it called the replaced script through `global.lp_value`) and none of the game's code while applied, and only the game's after revert. Private bytes +264 KB over cycles 10–100, 0 KB over cycles 50–100; linked objects and cached sources stayed at 4. Screenshots: applied shows `LIVE event: lp_value(3) = 30` in place of the version label, reverted shows the label and `live probe: lp_value(3) = 7` |
| YYC | Dwarf Eats Mountain 1.1.0 (Wine 11.23): `loc` and `gml_Object_oGUI_Step_0` | 1028 checks, 0 failures. `loc("probe")` = `LIVE probe` while applied and `probe` after revert; every value the game's compiled callers got while applied started with `LIVE ` (post-hook), none after the revert; 804 replaced calls. The event's compiled function (counted by a detour) did not run while patched; the linked event ran instead and called `getPriestCount()` (lowered to `script_execute`). Private bytes +8.0 MB over cycles 10–100 and +8.7 MB for the same frames with no replacement (`control=1`): the game's own growth. Screenshots: applied shows the HUD and tutorial texts as `LIVE ui.…` keys, reverted the real text |

Logs: `modloader/gml_runtime/tests/logs/`. Reproduce: `modloader/gml_runtime/README.md`, "Live
replacement test".

Smoke test (2026-11-14): `compiler/fixtures/runtime_gml/gmlrt_smoke.gml`, one source with no
game-specific names, through RunnerCompiler link mode (a `.gml` entry in `link.txt` runs
`gmlrt::CompileAndRun` on every run):

| Runner | Game | Result |
|---|---|---|
| VM | DELTARUNE launcher, Proton CachyOS 11 | 1000 runs, 5/5 checks PASS, 0 faults; 2 strings appended; +1.2 MB private bytes over runs 10–1000, all of it while the launcher settles (the earlier empty-snippet control grew the same) |
| YYC | Dwarf Eats Mountain 1.1.0, Wine 11.21 | 1000 runs, 5/5 checks PASS, 0 faults; 2 strings appended; +8.7 MB over runs 10–1000 vs +5.7 MB for the empty-snippet control (`gmlrt_noop.gml`), with the same slope (~155 KB per 100 runs) from run 400 on, so the growth is the game's, not per run |

Checks: the return value `"gmlrt smoke says 10"`, `global.gmlrt_smoke_runs` = 1000,
`self.gmlrt_smoke_sum` = 10 on the running object instance (the first instance-variable test on
YYC), `global.gmlrt_smoke_room_speed_ok` = true, and `show_debug_message` received the new
string. The unlinked code was the same for both games except the compile-time `push.s` indices;
the linked bytes differ in every runner id. `compiler/tests/test_gml_runtime.py` checks the
committed objects, linked bytes and logs (`compiler/fixtures/runtime_gml/README.md`).

Reproduce: build `compiler/build.sh` (win-x64, into `<game>/mods/tools/compiler`),
`compiler/RunnerCompiler/build.sh` and the fork YYToolkit (`tools/build_yytoolkit.sh`); copy
`RunnerCompiler.dll` and `YYToolkit.dll` to `mods/aurie/`, and `gmlrt_smoke.gml` + `link.txt` from
the fixture folder to `mods/aurie/runnercompiler/`; run the game as in "Reproduce" in the VM or
YYC section; read `runnercompiler/link.log`. On a YYC game also install the current loader
(`modloader/build.sh`) and disable other plugins.

### Function declarations (ROADMAP 43)

Snippets may declare functions: `function f() {}`, constructors, `static` (including static
methods) and struct literals with methods. Each of these is a child code entry inside the
snippet's buffer, as in a data.win.

- **Compile.** `ObjectCompiler.Compile` lists every child as a `child` record: byte offset of its
  entry, locals, arguments, and the constructor flag (from the SCPT entry UTMT creates). An object
  with children is written as `GMLO 2`. Linkers that only know `GMLO 1` refuse it instead of
  mislinking it. References to a child are ordinary `func` relocations naming its
  `gml_Script_*` name: `push.i` (2023 codegen), `pushref` (2024 codegen) and `call.i`.
- **Link.** `gmlo::Linker` gives each child a new runner script and resolves those relocations to
  its id. It appends a `CScript` to the runner's script table. The `CScript`'s `m_Code` is a child
  `CCode` on the parent's VMBuffer, entered at the child's offset (`CCode+0x9C`, in bytes), the
  way the runner builds child entries from CODE. The table is
  `RunnerScripts` in `gmlo_link.hpp`. It is found by value: the qword in the exe's data sections
  whose target array holds the same `CScript*`s as YYTK `GetScriptData`. Two layouts are verified
  around it (DELTARUNE `RE/10_vm_and_scripts.md`, "Script table"):
  - 2023 (DELTARUNE): `char** names`, `count`, `length`, `CScript**`;
  - 2024 (Dwarf Eats Mountain): `count` at `-0x20`, `length` at `-0x08`, then `CScript**` and a
    `std::vector<std::string>` of names.

  Arrays, names and records come from the runner's allocator (`YYAlloc`), because `Script_Free`
  releases them at game end. The record's vtable is the linker's own, with a destructor that
  frees nothing: the runner's destructor would delete the child `CCode` through a vtable it does
  not have. Both games exited cleanly through `game_end` after the test (below).
- **Constructors.** Bit 31 of `CScript::m_CompiledIndex` (and of `CCode+0xA8`) marks a
  constructor. `method()` copies it into the method's constructor flag, which `new` checks. On YYC
  the child `CCode` of a constructor also gets flag bit 1. `new` runs a VM constructor with a
  Locals object sized by the data.win's VARI max-locals count, and a YYC data.win has no VARI (0).
  It then frees that object unless flag bit 0 or 1 is set, so without the bit it frees null and
  faults (`Dwarf Eats Mountain.exe+0xEDA65A`). With bit 1, `VM::Exec` creates and frees the
  constructor's own Locals. The cost: calling such a constructor as a plain function (no `new`)
  does not free that call's Locals.
- **Name resolution.** A `func` relocation resolves to the object's own child first, then to the
  newest function any earlier linked object declared, then to the runner's names
  (`GetNamedRoutineIndex`). The runner's by-name lookup scans its names from the end, so it also
  finds the newest declaration. The link cache key includes those earlier declarations: an object
  that calls `rt_add` is linked again when another object declares `rt_add` anew. `gmlrt`'s
  compile cache re-asks the linker for objects that declare functions or call `gml_Script_*`.
  Running a cached object again re-declares its functions.
- **pushref (2024 codegen).** A function used as a value is `pushref` (extended opcode `0xFFF5`).
  Its operand is `(asset type << 24) | id` (script = 5 from 2024.4), so the compiler keeps the top
  byte and the linker writes the id into the low 24 bits. Before this change the whole operand was
  overwritten, which made the value an object reference: `callv` then failed with "Invalid callv
  target #2". The same rule fixes game scripts used as values on 2024 runners (ROADMAP 45).
- **Not freed, not removed.** Like linked code, appended scripts live for the process. A
  declaration in a snippet that is compiled again with different text adds new scripts; the old
  ones stay callable through methods that still hold them.

Test (2026-12-19): `modloader/gml_runtime/tests/FunctionDeclProbe.cpp`, one DLL for both runners,
with the global instance as `self`. It runs one snippet per construct (direct call, method
value, constructor, static, struct method), then a snippet declaring a function, a function with
a static, a constructor with a static method and a struct literal with a method (50 runs, the
static counter must keep counting and every run must reuse the first link), a second snippet
calling those functions, a redeclaration of `rt_add` followed by the second snippet again (which
must call the new `rt_add`), and an exception thrown in a declared function and caught by the
snippet. Then it calls `game_end`, which runs `Script_Free` over the grown table.

| Runner | Game | Result |
|---|---|---|
| VM | DELTARUNE launcher, Proton CachyOS | 21 checks, 0 failures; the script table grew from 237 to 251 (one script per child, consecutive ids); clean exit through `game_end` |
| YYC | Dwarf Eats Mountain 1.1.0, Wine 11.23 | 21 checks, 0 failures; 5690 → 5704 scripts (2024 names-vector layout); clean exit through `game_end` |

Fixtures and checks: `compiler/fixtures/function_decls` and `compiler/tests/test_gml_functions.py`
(objects for both data.wins, the linked bytes and child ids the game produced, the logs).
Reproduce: `modloader/gml_runtime/README.md`, "Function declaration test".

Known limitations (all runners):
- Live replacement (above) takes a function or event body (it may declare functions). A GML exception
  thrown inside a replaced script's linked code unwinds through the replacement callback; that
  path is untested. A hardware fault there is not caught.
- Declared functions become runner scripts that are never removed (above). A YYC constructor
  called without `new` does not free that call's Locals. Only runners with one of the two
  verified script-table layouts (2023, 2024) can link objects that declare functions; others
  refuse with "script table layout not recognized".
- Names come from the running game (ROADMAP 44, "Live compile context"); compiles that use the
  live context must run on the game thread. `#macro`s and enums declared in the game's own
  scripts are compile-time names that the runner does not keep, so they are unknown (they were
  with the data.win context too).
- On YYC only `call.i` of a game script is lowered (declared functions hold bytecode and are
  called directly). A game script used as a value is linked as a `pushref` script reference on
  2024 codegen (ROADMAP 43) but is not tested on YYC (ROADMAP 45).
- Linked code and compile results are never freed (by design: `VMBuffer::Prepare` caches by
  bytecode address). Each distinct snippet costs a few hundred bytes for the process lifetime;
  do not generate unbounded distinct sources.
- Game thread only for `Compile`/`Run`; after a fault (`err` starts with `exception`) the VM state
  is not unwound, so stop running linked code.
- Needs the fork YYToolkit (`ExecuteCodeObject`); `Ready` refuses older builds instead of crashing.
- `CCode`/`VMBuffer` offsets are taken from the 2024 runners (DELTARUNE, Dwarf Eats Mountain) and
  are not version-checked (ROADMAP 11 covers the probe; the same applies here).
- `RunnerStrings` finds the string table by value in the exe's data sections; a runner that keeps
  it elsewhere refuses string relocations.
- Plugins should not read files with a text-mode `std::ifstream` from `ModuleInitialize`: under
  Wine 11 it faulted in the builtin `ucrtbase` (`_ungetc_nolock`). RunnerCompiler reads with Win32.

## Live compile context (ROADMAP 44)

With loose mods active the game runs a patched data.win, so a compile context read from the
data.win on disk misses every name a mod adds: a mod script compiled as a `callv` on a variable
(which happens to work with the global instance as self), and a mod's object, sprite or sound
as an undefined variable (`Variable <unknown_object>.obj_drcheat ... not set before reading it`).
Built-ins that plugins register at run time (ModHost's `modloader_*`, extensions) were only known
because `DefineModloaderBuiltins` listed them by hand. Asset ids were the disk data.win's.

The compiler now asks the running game instead. `compiler/GmlObjectCompiler/LiveContext.cs`:

| Underanalyzer asks | Answered by | Runner side (`GmlRuntime.cpp`, `Runtime::Lookup`) |
|---|---|---|
| built-in function? (`IBuiltins.LookupBuiltinFunction`) | `LiveBuiltins`: UTMT's version list, then the runner; found names are added to `BuiltinList.Functions` | `Code_Function_Find` (YYTK `GetNamedRoutineIndex`) index below 100000: every built-in, including ones registered at run time |
| global function? (`IGlobalFunctions`) | `LiveGlobalFunctions`: `foo` is one when the runner has a script `gml_Script_foo` (GMLv2) or `foo`; found ones are defined in the base table as FUNC entries `gml_Script_foo` | `Code_Function_Find` index from 100000 up (the newest script of that name) |
| script id (`GetScriptId`, `GetScriptIdByFunctionName`) | `LiveGameContext`: runtime script index, typed as a script reference on 2023.8+ | same |
| asset id (`GetAssetId`) | `LiveGameContext`: runtime index, typed with the asset's reference type on 2023.8+; script and room-instance results are refused (as UTMT's own lookup) | `asset_get_index` + `asset_get_type`; a `VALUE_REF` result carries the index in its low word. Game thread only |
| audio group (`GetAssetId`) | the profile's audio group list (compile-time constants without a runtime lookup by name) | none |
| constants, built-in variables, version flags | UTMT's `BuiltinList` and `GlobalDecompileContext`, driven by the profile | none |

UndertaleModLib still encodes the instructions and keeps the strings and FUNC/VARI entries, on a
synthetic `UndertaleData` that holds no game names (`UndertaleData.CreateNew`, with the profile's
version, bytecode version, short-circuit, array copy-on-write and code-locals settings). Its code
builder calls some lookups on the concrete classes rather than the interfaces, which is why the
live answers are written into the shared tables as they are found. Misses are remembered for one
compile only, since the runner's tables grow (mods load, earlier snippets declare functions).

The code generation profile (`CodegenProfile`) is what the runner cannot tell: GameMaker version
and branch, bytecode version, short-circuit, array copy-on-write, whether FUNC has code locals,
VM or YYC, and the audio group names. Loose mods never change it. `SetLiveContext` reads it from
`<exe folder>\mods\cache\gmlrt\profile-<hash of the data.win path>.txt`, or, when that is
missing or was made from a different data.win (size and time), from the data.win (then writes the
cache). With a cached profile the data.win is not read at all, and the context is ready in 70-170
ms instead of a full data.win load.

Runtime side: `gmlrt::Init` (the owner) starts the CLR, then `SetLiveContext` with the
`LiveLookup` callback and warms the compiler with `return 0;`. Compiles go through `CompileLive`.
It falls back to the data.win context (`CompileObject`) when the compiler has no live exports (an
older release), when `SetLiveContext` fails, with `Options::liveContext = false` or with the
environment variable `GMLRT_CONTEXT=datawin`. `gmlrt::CompilerInfo()` starts with `context live`
when the live context is in use. Asset lookups call a built-in, so a live compile must run on the
game thread (where `gmlrt::Compile`, `ApplyLive` and `CompileAndRun` run anyway). On any other
thread (`gmlrt::CompileObject` from a worker) a snippet naming an asset fails to compile with
"asset names resolve on the game thread only" instead of resolving wrongly.

Offline check: `GmlObjectCompiler --live <data.win> <out> <snippets>` runs the same path with the
data.win's names standing in for the runner's (`DataWinNames`). `compiler/tests/test_gml_live_context.py`
compiles every runtime fixture plus `compiler/fixtures/live_context` both ways for the DELTARUNE
launcher (VM, 2023.6) and Dwarf Eats Mountain (YYC, 2024.14) and requires identical objects
(push.s operands aside: compile-time string indices, which the linker replaces).

Live (2026-12-19), test plugin `LiveContextProbe` (`modloader/gml_runtime/tests`, checks in
`tests/livecontext/`, logs in `tests/logs/livecontext_*`), with ModHost installed for its
`modloader_*` built-ins:

| Runner | Game | Result |
|---|---|---|
| VM | DELTARUNE chapter 1 with the CheatMenu loose mod, Proton CachyOS | 16 checks, 0 failures: calls of `scr_drcheat_nospare`/`scr_drcheat_flagnames` (only in the patched data.win) compile to `call.i gml_Script_scr_drcheat_*`, a mod script as a value, the mod's `obj_drcheat`, `spr_drcheat_icon` and `snd_drcheat_open` with their runtime ids, `modloader_data_dir` as a direct call, game names and audio groups. Profile read from the data.win on the first run (344 ms), cached afterwards (68-91 ms). Control run with `GMLRT_CONTEXT=datawin`: the three mod assets fail with "not set before reading it" and the mod script compiles to a variable call |
| YYC | Dwarf Eats Mountain 1.1.0, Wine 11.23 | 14 checks, 0 failures: a compiled game script call (`call.i`, lowered to `script_execute` by the linker), objects, sprites, fonts, rooms, sounds and an audio group through 2024 asset references, `modloader_data_dir` as a direct call |

Both runs also checked that a compile on a worker thread refuses asset lookups with the
game-thread error, and ended through `game_end` with a clean exit.

## Spike plugin (`RunnerCompiler/`, `build.sh`)

The plugin is read-only toward the game unless a link plan is installed. On load it:
- starts the CLR on a worker thread and compiles a test snippet, writing the result to
  `mods/aurie/runnercompiler/report.txt` and `aurie.log`;
- dumps the VMBuffer bytecode of the first 400 distinct scripts that run, writing `index.tsv`
  and `*.bin`;
- if `mods/aurie/runnercompiler/capture.txt` exists (one code-name prefix per line, `#` for
  comments), it walks the runner's global CCode list on the first `EVENT_OBJECT_CALL`. This
  covers every code entry, whether it has run or not, and the bytes are already fixed up. It
  copies each matching entry's VMBuffer to `runnercompiler/capture/<name>.bin`, with metadata in
  `capture.tsv`. The list head is a static RVA (`0x8C9EC8`, RE/10), so the walk only runs when the
  exe's TimeDateStamp is `0x685E7007`. Otherwise it logs "named capture skipped";
- if `mods/aurie/runnercompiler/link.txt` exists, it runs the entries listed there through
  `gmlrt` and skips the dump: `.gmlo` objects are linked and run, `.gml` sources are
  compiled in the game and run with `CompileAndRun` ("Runtime GML API", "VM: running linked
  bytecode" below). Link mode works on VM and YYC runners.

To disable it, rename `mods/aurie/RunnerCompiler.dll` to `RunnerCompiler.dll.off`.

The served data.win is the vanilla `-game` file only when no loose mods are active. When loose
mods are active, the game reads the patched data from the loader's pipe. Compare against
`DR_OUT_PIPE` output, or run the dump with loose mods disabled.

## Live run and fixtures (ROADMAP 41)

Result (2026-11-13, Proton): `compiler/fixtures/runtime_bytecode/` holds seven snippets with
paired pre-fixup and runtime bytecode. See its README for the snippet list and findings. The
game ran without crashing. To reproduce (Linux + Proton; on Windows run `DELTARUNE.exe` directly
and skip the Proton variables):

1. Build: `compiler/RunnerCompiler/build.sh` (plugin) and `compiler/build.sh linux-x64` (offline
   LooseModCompiler). The game needs the loader, YYToolkit and the win-x64 compiler in
   `mods/tools/compiler/` (see `compiler/README.md`).
2. Back up `mods/aurie/RunnerCompiler.dll`, `mods/aurie/runnercompiler/`, `aurie.log` and
   `mods/modloader*.log`.
3. Install:
   ```sh
   G=<game dir>
   cp compiler/RunnerCompiler/build/RunnerCompiler.dll $G/mods/aurie/
   cp -r compiler/fixtures/runtime_bytecode/mod/RuntimeBytecodeFixtures $G/mods/
   mkdir -p $G/mods/aurie/runnercompiler
   printf 'gml_GlobalScript_rcfx_\ngml_Script_rcfx_\n' > $G/mods/aurie/runnercompiler/capture.txt
   ```
   The fixture mod has only a root `code/` folder, so it patches only the launcher's data.win.
   Other installed mods do not touch the launcher.
4. Run the launcher (no `-game`, so no input is needed):
   ```sh
   cd $G && STEAM_COMPAT_DATA_PATH=<library>/steamapps/compatdata/1671210 \
     STEAM_COMPAT_CLIENT_INSTALL_PATH=~/.local/share/Steam SteamAppId=1671210 \
     WINEDLLOVERRIDES="version=n,b" <proton dir>/proton run ./DELTARUNE.exe
   ```
   Wait for `[RunnerCompiler] named capture: walked N of N CCode objects, 14 matched` in
   `aurie.log`, check that `mods/modloader.log` says `compiled OK ... bytes served`, then kill the
   `DELTARUNE.exe` process by PID.
5. Rebuild the served data.win offline. The output is deterministic and matches the served size:
   ```sh
   : > served.raw
   DR_MOD_DIRS=$PWD/compiler/fixtures/runtime_bytecode/mod/RuntimeBytecodeFixtures DR_OUT_PIPE=$PWD/served.raw \
       compiler/build/linux-x64/LooseModCompiler load $G/data.win
   ```
6. Pair and list the entries, then summarise:
   ```sh
   python3 compiler/tools/runtime_bytecode_fixtures.py served.raw $G/mods/aurie/runnercompiler/capture \
       compiler/fixtures/runtime_bytecode/launcher \
       --source compiler/fixtures/runtime_bytecode/mod/RuntimeBytecodeFixtures/code
   python3 compiler/tools/compare_runtime_bytecode.py served.raw $G/mods/aurie/runnercompiler/capture
   ```
7. Restore the backups and remove `mods/RuntimeBytecodeFixtures`.

To add a snippet, add `gml_GlobalScript_rcfx_<name>.gml` (one `function rcfx_<name>()`) to the
fixture mod and rerun steps 3–6. Child entries (`gml_Script_*`) get a VMBuffer for the whole
parent buffer, not parent + child offset. `compare_runtime_bytecode.py` now compares from the
buffer start for that reason.

## Load-time operand fixup (ROADMAP 4, analysis)

Derived from the 14 fixture pairs in `fixtures/runtime_bytecode/launcher` and implemented in
`tools/bytecode_fixup.py`. `tests/test_bytecode_fixup.py` relinks every offline dump and checks
it is byte-equal to the runtime dump. `compare_runtime_bytecode.py` classifies every operand word
by kind and exits 1 if the rules do not explain a word. Current result: 0 unexplained.

```sh
python3 -m unittest discover -s compiler/tests -v                     # committed fixtures only
DR_SERVED_WIN=served.raw python3 -m unittest discover -s compiler/tests -v   # also re-derive from data.win
python3 compiler/tools/compare_runtime_bytecode.py served.raw compiler/fixtures/runtime_bytecode/launcher/runtime
python3 compiler/tools/bytecode_fixup.py check served.raw compiler/fixtures/runtime_bytecode/launcher
```

### What changes and what does not

The runner rewrites exactly one word per reference instruction: the operand word that follows a
variable or function reference. It does this in place, in its loaded copy of data.win. Nothing
else changes. Counts across all pairs:

| Operand kind | Words | Changed | Rule |
|---|---|---|---|
| Variable reference (`push`/`pop`/`pushloc`/`pushglb`/`pushbltn`, every instance type) | 112 | all | V |
| Function reference, `call` (built-in 30, script 6) | 36 | all | F |
| Function reference, `push.i` of a function (method/`function` declarations) | 14 | all | F |
| Branch offset (`b`, `bt`, `bf`, `pushenv`, `popenv`) | 18 | none | kept |
| String index (`push.s`) | 12 | none | kept |
| Other immediates (`push.i/.l/.d/.v`, `pushi`) | 100 | none | kept |
| Opcode words (type, instance type, comparison, `dup`/`conv` bits) | all | none | kept |

String operands are **not** remapped. A `push.s` operand stays the STRG index, so injected code
only needs its strings to exist in the runner's string table at the same index (or appended).
Branch offsets are relative and stay as they are.

### Rule C: the file-side reference chain

In the file, the operand words of all references to one name form a linked list (UTMT writes
it on save, Underanalyzer output goes through it):

- VARI entry (20 bytes: name, instance type, var id, occurrences, first address) and FUNC
  entry (12 bytes: name, occurrences, first address) give the head. VARI's first address is the
  instruction. FUNC's (GMS 2.3+) is the operand word, so subtract 4.
- Variable operand word: bits 27..31 are the reference type (`0xA0` normal, `0x80` stack top,
  `0x00` array, `0x10`/`0x90` array push/pop-af, `0xE0` instance; only `0xA0`, `0x80` and `0x00`
  occur in the fixtures); bits 0..26 are the link.
  A function operand word is the link in full.
- Link at every occurrence but the last = byte distance from this instruction to the next
  occurrence. The last occurrence holds the name's STRG index instead. (Checked on all 930
  non-empty chains in the served data.win.)
- Chains run through the CODE blob in file order and cross entry boundaries, so a buffer's
  relocations are the chain addresses that fall inside `[start, start + length)`.

`relocations_from_data_win(d, start, length)` walks this. For injected code, the compiler
already knows each reference instruction and its name. Emit the relocation list `(offset, kind,
name)` from the instruction list, do not build chains.

### Rule V: variable references

```
mem = (file & 0xF8000000) | (var_id(name) & 0x07FFFFFF)
```

Reference-type bits are kept. The instance type is in the opcode word and is not touched.
`var_id`:

- **Built-in** (VARI var id or instance type `-6`, e.g. `x`, `y`, `image_alpha`,
  `room_speed`, `argument0`): the runner's built-in variable index. It is not in data.win.
  The fixtures read these off the runtime dump. At run time YYTK `GetBuiltinVariableIndex`
  returns the same index (checked live on the launcher: `room_speed` 136, `x` 0).
- **User** (everything else, any instance type: self, other, global, local, stack-top, array):
  `100000 + slot`. While loading, the runner walks VARI in file order and finds-or-adds each
  non-built-in name in **one** table shared by self, global and local variables; the slot is the
  insertion index. So a local `i` and an instance `i` have the same id. The fixtures confirm it
  over all 463 slots: local `i` is slot 49, from game code early in VARI, and the fixture names
  are 444–462 at the end.
- A name the runner has never seen gets the next free slot (`Resolver.var_id`). Observed live on
  both runners: YYTK `GetVariableSlot` (the runner's `Code_Variable_FindAlloc_Slot_From_Name`)
  returns the id (100000 + slot) and allocates new names in call order. "Next free" means the
  runner's live count, not the data.win's: on the launcher the first new name got slot 447
  although VARI defines 444, because the game had created 3 names at run time before.

### Rule F: function references

```
mem = func_id(name)            # the whole word
```

- **Built-in** function (`abs`, `method`, `@@NewGMLArray@@`, ...): the runner's routine index
  (the `Code_Function_Find` index). It is not in data.win. Fixtures: `method` = 162, `abs` =
  200, `floor` = 202, `array_length` = 170, `@@NewGMLArray@@` = 2253.
- **Script** (`gml_Script_*`): `100000 + SCPT index`. SCPT is in file order, and
  `script_indices(d)` reads it.

### Worked examples

`gml_GlobalScript_rcfx_globals` (file offset `0x3b3e4`), source `global.rcfx_counter = 5;
global.rcfx_counter += 1; return global.rcfx_counter * 2;`:

```
 off  op        file      runtime
   8  pop.v.i   4525fffb  4525fffb    instance -5 (global), kept
  12            a0000008  a0018862    chain +8 -> 16;  0xA0 | 100000+450
  20  push      a0000010  a0018862    chain +16 -> 32
  36  pop       a0000008  a0018862    chain +8 -> 40
  44  pushglb   a000048e  a0018862    last link: STRG 1166 = "rcfx_counter"
  68  push.i    00000481  0001878f    function gml_Script_rcfx_globals: 100000 + SCPT 239
  88  call      000000ac  000000a2    built-in method = 162
 104  pop       8000048f  80018863    stack-top ref kept (0x80); rcfx_globals slot 451
```

- Array ref, `gml_GlobalScript_rcfx_arrays@76` local `arr`: `00000040` -> `0001885c`.
  Ref type `0x00` is kept, and slot 444 gives 100444 = `0x1885c`.
- Built-in, `rcfx_builtins@112` `pushbltn room_speed`: `a000037d` -> `a0000088` (index 136).
- Script call, `rcfx_scripts@20` `call gml_Script_strlen`: `00000027` -> `000186f1`
  (SCPT 81).

### Child entries

`gml_Script_rcfx_*` (child offset 4) gets a VMBuffer for the whole parent buffer, so its runtime
dump equals the parent's. Its relocations are the parent's: apply the fixup once per buffer.

### Using it

```python
from bytecode_fixup import Reloc, Resolver, apply_fixup
linked = apply_fixup(code, relocs, resolver)   # relocs: [Reloc(offset, "var"|"func", name, inst_type)]
```

For live injection the runner's own tables back the same rules: `gmlo::Linker` (C++, in the
game) and `tools/gml_object.py` (offline, the same `.gmlo` format) are described in "Linking and
running compiled GML" below.

## Linking and running compiled GML (ROADMAP 4)

Three steps, the same on VM and YYC runners:

1. **Compile** (offline): `compiler/GmlObjectCompiler` turns a GML snippet into a linkable object
   (`.gmlo`, text): Underanalyzer's bytecode with every reference operand left open, plus a
   relocation table. The data.win is only the compile context (asset names, scripts, version).
   ```sh
   dotnet build -c Release compiler/GmlObjectCompiler -o compiler/build/gmlobj
   compiler/build/gmlobj/GmlObjectCompiler <game>/data.win <out dir> snippet.gml...   # -> <out>/snippet.gmlo
   ```
   The code entry is `gml_GlobalScript_<stem>` unless the file stem already starts with `gml_`.
   Format (one record per line; `tools/gml_object.py` documents and reads it):
   ```
   GMLO 1
   name gml_GlobalScript_rcl_globals
   locals 1
   args 0
   local arguments                           # informational
   code c0060000 0000047c 07560000 ...       # u32 words, hex; open operands hold 0 / the ref bits
   reloc 0 string rcl_counter                # offset = instruction; operand word = offset + 4
   reloc 12 func variable_global_exists
   reloc 36 var -5 rcl_counter               # var <compile-time instance type> <name>
   end
   ```
   An object whose source declares functions is `GMLO 2` and adds one record per declared
   function (child entry), before `code`: `child <byte offset> <locals> <args> <constructor 0|1>
   <gml_Script_name>` ("Function declarations" under "Runtime GML API").
2. **Link** (in the game, game thread): `modloader/include/gmlo_link.hpp`, header-only.
   ```cpp
   #include <gmlo_link.hpp>
   if (!gmlo::HasExecuteCodeObject(yytk)) return;          // YYToolkit without it would crash
   gmlo::Linker linker(yytk);                               // keep it for the process lifetime
   gmlo::Object obj; std::string err;
   if (!gmlo::Parse(gmloText, obj, err)) ...;
   gmlo::Linked* code = linker.Link(obj, err);              // nullptr + err on an unknown name
   ```
   | Operand | Linked to | From |
   |---|---|---|
   | `var` | `(ref-type bits) \| id`: built-in index, else 100000 + slot | YYTK `GetBuiltinVariableIndex` (not for locals); else `GetVariableSlot`, which registers new names |
   | `func` | built-in routine index, or 100000 + script index | YYTK `GetNamedRoutineIndex` (`Code_Function_Find`) |
   | `string` | index in the runner's string table | existing strings by content; new ones appended (`gmlo::RunnerStrings`) |

   On YYC, `call.i` of a script is also lowered to `script_execute` (YYC section). The linked words
   go into a zeroed `VMBuffer` (length, bytecode) and a zeroed `CCode` (kind 1, VMBuffer, name,
   index -1, locals, args; compiled function null). Linking an identical object again returns the
   cached `Linked`, so relinking does not allocate.
3. **Run**:
   ```cpp
   RValue result;
   if (!linker.Run(code, self, other, result, err)) ...;   // err: "exception 0x... at module+0x..." or a Code_Execute failure
   ```
   `Run` calls YYTK `ExecuteCodeObject` (the runner's `Code_Execute`) under SEH. `self` must be a
   real instance if the code touches instance or built-in instance variables. The return value of
   the snippet lands in `result`.

Rules:
- **Game thread only**, e.g. from an `EVENT_OBJECT_CALL` or `EVENT_FRAME` callback.
- **Never free linked code.** `VMBuffer::Prepare` caches the threaded form of a buffer by its
  bytecode address; a new buffer at a freed address would run the old code. Each distinct object
  costs a few hundred bytes for the life of the process; running it again costs nothing.
- **After a fault, stop.** SEH catches it, but the VM's frame state is not unwound.
- **YYToolkit must have `ExecuteCodeObject`** (the fork, `external/YYToolkit` 85ce5b9 or later;
  build with `tools/build_yytoolkit.sh`). `gmlo::HasExecuteCodeObject` checks the interface vtable
  first. The `YYToolkit.dll` installed in the test game (2026-11-08 build) does not have it: the
  call jumped into YYToolkit's data and crashed the game.
- Snippets may declare functions (ROADMAP 43, "Function declarations" under "Runtime GML API").

Users: `gmlrt` ("Runtime GML API"), `compiler/RunnerCompiler` link mode (VM and YYC) and
`modloader/yyc_vm_probe` (YYC).

## YYC: running linked bytecode (ROADMAP 4, YYC half)

Verified 2026-11-14 on Dwarf Eats Mountain 1.1.0 (YYC, runner 2024.14.4.268, Wine 11): four GML
snippets were compiled with Underanalyzer, linked against the live game and run on the YYC
runner's embedded VM, 3 rounds × 100 runs on separate frames. Every side-effect check passed in
every round, with no fault and +0 KB private bytes per 100 runs. Log:
`modloader/yyc_vm_probe/gmlo/dwarf_eats_mountain.log`.

| Snippet (`modloader/yyc_vm_probe/gmlo/`) | Covers | Verified through YYTK, outside the bytecode |
|---|---|---|
| `gmlo_globals` | global set, `+=`, read-back | result `12`, `global.gmlo_counter` = `6` |
| `gmlo_debug` | `show_debug_message` with a new string, a `for` loop, locals, `string()` | result `6`; the hooked built-in saw `"gmlo debug message 6"` once per run (300 of 300); `global.gmlo_last_message` matches |
| `gmlo_script` | calls to a compiled script, inside a loop | `global.gmlo_script_result` = `gml_Script___spelunker_minutes_to_seconds(2)` called natively (`120`); the loop total = the script at 6 (`360`) |
| `gmlo_builtin` | built-in variable read (`pushbltn room_speed`) | `global.gmlo_room_speed` = YYTK `GetBuiltin("room_speed")` (`60`) |

### Pipeline

1. **Compile** (offline): `compiler/GmlObjectCompiler <game data.win> <out> <snippet.gml>...`
   writes a `.gmlo`: Underanalyzer's bytecode with every reference operand left open, plus the
   relocations `(offset, var|func|string, name)`. A YYC data.win has no `CODE`/`VARI`/`FUNC`
   chunks; `PrepareContext` adds empty ones and declares every `gml_Script_X` in `SCPT` as the
   global function `X`, so calls compile to `call.i gml_Script_X`. The prepared function table
   must be passed to `CodeImportGroup` (`new GlobalDecompileContext(data, data.GlobalFunctions)`):
   a fresh context rebuilds it from `CODE`, drops the declarations, and script calls then compile
   as `callv` on an instance variable.
2. **Link** (in the game, on the game thread): `modloader/include/gmlo_link.hpp`, `gmlo::Linker`.
   Every id comes from the runner, none from data.win:

   | Operand | Resolved with | Dwarf values |
   |---|---|---|
   | built-in variable | YYTK `GetBuiltinVariableIndex` (not tried for locals, instance type -7) | `room_speed` = 139. DELTARUNE's VM fixtures have 136, so built-in indices change between runner versions |
   | any other variable (global, self, local) | YYTK `GetVariableSlot`, the runner's find-or-allocate on its one name table | existing names keep their id (`n` 107572); new names get the next free ids in link order (111131, 111132, ...). This settles the open item in Rule V for YYC |
   | function | YYTK `GetNamedRoutineIndex` | `string` 266, `show_debug_message` 1280, `script_execute` 804, `gml_Script___spelunker_minutes_to_seconds` 104448 (100000 + index) |
   | string | `gmlo::RunnerStrings::Intern` (below) | existing strings keep their data.win index; `"gmlo debug message "` was appended as 15096 |

3. **Run**: the linked words go into a hand-built `VMBuffer` + `CCode` and through YYTK
   `ExecuteCodeObject` (the runner's own `Code_Execute`, from the repo's YYToolkit fork).

### Layout: the same on both runners

`Code_Execute` (`0x140ECE8C0`), `VM::Exec` (`0x140EF1C30`) and `VMBuffer::Prepare` (`0x140F75760`)
in the Dwarf exe read the same `CCode` and `VMBuffer` fields that RE/10 documents for DELTARUNE's
VM runner:

| Field | Offset | Set by the linker |
|---|---|---|
| `CCode` size | `0xB8` | allocated zeroed |
| kind | `+0x10` | 1 |
| `VMBuffer*` | `+0x68` | the linked buffer |
| name | `+0x80` | the object's name |
| script index | `+0x88` | -1 |
| compiled function | `+0x90` | **null.** This is the only YYC-specific field. On YYC, `Code_Execute` calls it when it is set and falls through to `VM::Exec` when it is null. The VM runner's `Code_Execute` makes the same check (`call [[+0x90]+8]`), so null is right there too |
| local count | `+0xA0` | `.gmlo` `locals` (`VM::Exec` makes a locals object when > 0) |
| argument count | `+0xA4` | `.gmlo` `args` |
| `VMBuffer` size | `0x30` | allocated zeroed (no vtable needed: it is never destroyed) |
| bytecode length / pointer | `+0x08` / `+0x18` | the linked words |
| threaded code / jump table | `+0x20` / `+0x28` | filled by `VMBuffer::Prepare` on the first run |

**Never free or reuse a bytecode buffer.** `VMBuffer::Prepare` caches the threaded form in a hash
keyed by `(bytecode address + 1) & 0x7FFFFFFF`. A new buffer at a freed buffer's address would run
the old code. Link once, then run the same `CCode` as often as needed. The linker leaks the few
hundred bytes per linked object on purpose.

### Fixup differences on YYC

- **Script calls are lowered.** `VMBuffer::Prepare` selects the `call.i` handler by id: below
  100000 is the built-in handler; 100000–500000 is the script handler (except 499999). The
  script handler runs the script's `CCode` as bytecode. YYC scripts have none, so it faults (the
  probe's raw `call.i` gets `0xC0000005`). On YYC the linker therefore rewrites each `call.i` to
  a script:
  ```
  call.i gml_Script_X(argc=n)   ->   push.i <id of gml_Script_X>; conv.i.v; call.i script_execute(argc=n+1)
  ```
  The pushed id lands on top of the stack, so it becomes `script_execute`'s first argument.
  Inserting 3 words moves the code after the call. The linker fixes every branch (`b`/`bt`/`bf`/
  `pushenv`/`popenv`, a 23-bit signed offset in words; the `popenv` exit magic `0xF00000` is left
  alone) and every later relocation. A branch to the call lands on the inserted `push.i`. In
  `gmlo_script` the loop's `bf +17` became `bf +20` and its `b -20` became `b -23`.
- **Strings work as on VM.** YYC keeps `STRG`, and the VM's `push.s` handler (the `Push` handler
  `0x140EE45E0`, type 6) reads `chars = image + table[i] + 4`. `image` is the loaded data.win
  (the FORM header). `table` is a `uint32_t[]` of STRG entry offsets; on Dwarf it starts as
  STRG's own offset array inside the image. `RunnerStrings` finds both pointers by value: it
  scans the exe's writable data sections for a pointer to a FORM image whose `STRG` parses, and
  for a pointer to the first eight STRG offsets. The slot on Dwarf is `0x141B6F780` (RVA
  `0x1B6F780`). A string the game already has keeps its index. A new string is appended: its
  text goes into memory within 4 GB above the image (the table holds 32-bit offsets), and the
  table pointer is swapped to a grown copy. Each appended string is read back through the VM's
  own `push.s` (`ReadRunnerString`), and every one matched. DELTARUNE's VM runner reads strings
  the same way, and the same code appends new strings there (see the VM section).
- Variable and built-in-call operands are the same as on VM: `(ref bits) | id`, and the whole id.

### Reproduce (Linux, Wine)

```sh
modloader/yyc_vm_probe/build.sh                       # YYCVmProbe.dll
tools/build_yytoolkit.sh                              # fork YYToolkit.dll with ExecuteCodeObject (out/yytk)
modloader/build.sh                                    # current loader: older ones crash under Wine 11
modloader/yyc_vm_probe/gmlo/compile.sh "<game>/data.win" "<game>/gmlo"
# back up <game>/version.dll and <game>/mods, then install: build/version.dll as version.dll,
# out/yytk/YYToolkit.dll and YYCVmProbe.dll in mods/aurie (other plugins disabled)
cd "<game>" && WINEPREFIX=<prefix> WINEDLLOVERRIDES="version=n,b" WINEDEBUG=-all wine "Dwarf Eats Mountain.exe"
# wait for "YYCVmProbe done" in <game>/yyc_vm_probe.log, then: WINEPREFIX=<prefix> wineserver -k
```

Keep `.gmlo` files out of `mods/`, since the DELTARUNE loader treats every folder there as a loose
mod. Under the loader the runner's stdout is not captured, so the probe hooks `show_debug_message`
to count the messages.

### Limitations (YYC)

- ~~`GmlObjectCompiler` rejects code that creates child entries.~~ Done (ROADMAP 43, "Function
  declarations").
- Only `call.i` is lowered. A script used as a value (`push.i` of a function id, e.g.
  `method(undefined, X)` or `callv` on it) is linked unchanged. It probably reaches the same
  faulting script path when called; this is untested. (2024 codegen pushes such values with
  `pushref`, linked as a script reference since ROADMAP 43; declared functions work this way.)
- The probe's snippets run with the global instance as `self`. Instance variables on a real
  instance were verified on YYC later by the `gmlrt_smoke` run ("Runtime GML API").
- `RunnerStrings` assumes the runner keeps the image pointer and the table pointer in the exe's
  own data section. If either is missing, the linker refuses string relocations.

## VM: running linked bytecode (ROADMAP 4, VM half)

Verified 2026-11-14 on the DELTARUNE launcher (VM runner, `DELTARUNE.exe` stamp `0x685E7007`,
vanilla `data.win`, Proton CachyOS 11) with the RunnerCompiler plugin's link mode and the fork
YYToolkit. Five snippets were compiled with Underanalyzer against the launcher's data.win,
linked by `gmlo::Linker` and run 1000 times each, once per object event, against that event's
instance. Every check passed, with no fault. Fixtures, plan and logs:
`compiler/fixtures/runtime_link/`.

| Snippet | Covers | Verified outside the bytecode (YYTK / hooked built-in) |
|---|---|---|
| `rcl_globals` | `variable_global_exists`, global set, `+=`, read-back | result 1000; `global.rcl_counter` = 1000 |
| `rcl_debug` | `show_debug_message` with a new string, `string()`, ternary | `show_debug_message` (hooked) received `"[rcl] linked bytecode says hello, run 1"` and `"..., run 100"`; `global.rcl_debug_runs` = 1000 |
| `rcl_script` | call to the launcher script `gml_Script_strlen` and the built-in `abs` | result and `global.rcl_strlen` = `strlen("linked!") + abs(-100)` = 107 |
| `rcl_instance` | locals, a `for` loop, an instance variable on `self`, built-in `x` | `self.rcl_sum` = 45 on the running instance; the result is that instance's `x` |
| `rcl_strings` | array literal (`@@NewGMLArray@@`), `array_length`, string concatenation | result `"rcl new string:2"` |

What the run showed:
- **Ids.** All lookups agree with the ids the launcher's own bytecode uses
  (`fixtures/runtime_bytecode/launcher/links.json`): `room_speed` 136, `x` 0, `i` 100049,
  `method` 162, `abs` 200, `@@NewGMLArray@@` 2253, `gml_Script_strlen` 100081. On this runner
  `GetVariableSlot` returns the full id (100000 + slot). New names got 100447–100452 in link
  order.
- **Strings.** `RunnerStrings` found the image pointer and the string table slot by value; the
  slot is exe+`0x6A9E20`, the global the `push.s` handler reads (`VM_Exec.cpp`, `0x1401C8B55`:
  `mov edx, [table + i*4]; rbx = image + 4 + edx`). The STRG chunk handler sets it to
  `image + STRG + 12` (`0x1400B7631`), so the original table lives inside the data.win image and
  is never freed on its own; swapping in a grown copy is safe. 1144 strings were found, 7
  appended (1144–1150), and they print and compare correctly.
- **`CCode`.** The zeroed `CCode`/`VMBuffer` from the YYC section works unchanged. The VM
  runner's `Code_Execute` (`0x1401BBC90`) reads kind `+0x10` (1 or 2 run code, 3 returns a
  constant), the compiled function `+0x90` (if set it is called instead, as on YYC), the
  VMBuffer `+0x68` (length > 0). `VM::Exec` (`0x1401CFCF0`) reads name `+0x80`, the debug
  buffer `+0x70`, `+0x78`, start offset `+0x9C` (0) and argument count `+0xA4`, and creates the
  locals object. No vtable is needed.
- **Linked bytes are deterministic**: three runs produced identical buffers
  (`fixtures/runtime_link/linked/`), and `tests/test_gml_object.py` reproduces them offline.
- **Memory.** Private bytes, sampled every 100 runs: the full plan and a control plan that runs
  an empty snippet (`return 0;`) both grow about 1 MB over runs 10–1000, all of it before run
  500 while the launcher settles; from run 500 to 1000 both stay within 0.1 MB. Relinking each
  object before every run returned the cached object each time (1000 of 1000). In two earlier
  runs of the full plan, private bytes at run 10 were still lower (116–121 MB) and rose 15–17 MB
  before run 400 to the same 133–136 MB level, then stayed flat: the launcher was still loading
  when the runs started.

### Link mode in the RunnerCompiler plugin

`mods/aurie/runnercompiler/link.txt` lists `.gmlo` objects or `.gml` sources (paths relative to
that folder), run counts and checks:

```
# <object> <runs> [check ; check ...]
rcl_globals.gmlo   1000  result 1000 ; global rcl_counter 1000
rcl_debug.gmlo     1000  debug [rcl] linked bytecode says hello, run 1
rcl_instance.gmlo  1000  self rcl_sum 45
```

Checks run after the last run: `result <v>` (the snippet's return value), `global <name> <v>`,
`self <name> <v>` (read with YYTK `GetInstanceMember`), and `debug <text>` (`show_debug_message`
was called with exactly that text; the plugin hooks the built-in, because the game's stdout is
lost under Proton). Numbers compare as numbers, anything else as a string. The plugin waits 200
object events, links everything on the first object event after that, then runs each object
once per object event (`gml_Object_*` only, so `self` is a real instance). It writes
`runnercompiler/link.log` and the linked bytes to `runnercompiler/linked/<stem>.bin`, logs
private bytes every 100 runs, and stops at the first fault.

### Reproduce (Linux + Proton)

```sh
G=<game dir>
compiler/RunnerCompiler/build.sh && tools/build_yytoolkit.sh       # plugin; fork YYToolkit (out/yytk)
dotnet build -c Release compiler/GmlObjectCompiler -o compiler/build/gmlobj
F=compiler/fixtures/runtime_link
compiler/build/gmlobj/GmlObjectCompiler $G/data.win /tmp/gmlo $F/src/*.gml    # or use $F/objects
# back up mods/aurie/{RunnerCompiler.dll,YYToolkit.dll,runnercompiler/}, aurie.log, mods/*.log
cp compiler/RunnerCompiler/build/RunnerCompiler.dll out/yytk/YYToolkit.dll $G/mods/aurie/
cp $F/objects/*.gmlo $F/link.txt $G/mods/aurie/runnercompiler/
# run the launcher as in "Live run and fixtures" step 4 for ~75 s, then kill DELTARUNE.exe
cat $G/mods/aurie/runnercompiler/link.log
python3 -m unittest discover -s compiler/tests                       # offline link == live bytes
DR_LAUNCHER_WIN=$G/data.win python3 -m unittest discover -s compiler/tests   # + load-order checks
# restore the backups
```

`link_noop.txt` is the memory control. The snippets need the vanilla launcher (`rcl_script`
calls `gml_Script_strlen`; the expected ids in the tests are the launcher's).

### Limitations (VM)

- Only whole snippets run, through `Code_Execute`. Swapping a linked buffer into an existing
  script's `CCode` (script replacement) and calling linked code from other GML are not done.
- ~~Function declarations, `static`, and anything else that creates child entries are rejected
  by `GmlObjectCompiler`.~~ Done (ROADMAP 43, "Function declarations").
- ~~Compile-in-game is two steps.~~ `RuntimeExports.CompileObject` emits `.gmlo` in the game, and
  `gmlrt::CompileAndRun` does compile, link and run in one call ("Runtime GML API").
- The memory figures are process-level; they show no growth per run, not a byte-exact
  accounting of the runner's heap.

## Generalizing

Nothing in `ClrHost`, `RuntimeExports`, `gmlrt`, `gmlo::Linker` or the dump code is
DELTARUNE-specific: the same plugin and plan ran on a VM and a YYC game. The DELTARUNE parts are
ImportLooseMod's folder conventions and the CheatMenu/SpriteInspector mods. To embed this in
YYToolkit, it would ship `ClrHost` plus a C API over `gmlrt`
(`YYTK::RunGml(source, self, result)`), behind an optional dependency on the compiler folder. The
next step in this repo is one shared `Runtime` per process as an Aurie interface (ROADMAP 46).
