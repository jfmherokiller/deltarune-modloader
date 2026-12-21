# gml_runtime: one GML runtime per game process (ROADMAP 46)

Runs GML source in a live GameMaker game, VM or YYC: compile in-process (the .NET compiler in
`<game>/mods/tools/compiler`), link against the live runner (`gmlo_link.hpp`), run through the
runner's `Code_Execute`. API and design: `modloader/include/gml_runtime.hpp` and
`compiler/RUNTIME_COMPILER.md`, "Runtime GML API".

```cpp
#include <gml_runtime.hpp>
gmlrt::Init(module, yytk);                       // ModuleInitialize or later
// game thread, once gmlrt::CompilerState() == gmlrt::CompilerReady:
RValue result; std::string err;
if (!gmlrt::CompileAndRun("return 6 * 7;", self, result, err)) log(err);
```

## One runtime, many plugins

The first plugin whose `gmlrt::Init` runs creates the runtime and publishes it as the Aurie
interface `GmlRuntime`; every later plugin attaches to it (the `GmScriptHooks` pattern). The
runtime owns everything that must exist once per process:

- the CLR: hostfxr cannot host a second runtime in one process;
- the `gmlo::Linker`, with its link cache and the runner string table it appends to;
- the compile cache (source text to linked code): a snippet compiled by one plugin is not compiled
  again by another.

There is no separate runtime DLL. Every user compiles `source/GmlRuntime.cpp` and
`source/ClrHost.cpp` in, so whichever plugin loads first can own the runtime:

```sh
bash modloader/build_yytk_plugin.sh <plugin dir> <Name> <your sources> \
    "$ROOT/modloader/gml_runtime/source/GmlRuntime.cpp" "$ROOT/modloader/gml_runtime/source/ClrHost.cpp"
```

The interface is versioned (`InterfaceMajor`/`InterfaceMinor`); new methods go at the end only.
`gmlo::Linked` and `gmlrt::Stats` are shared structs: append fields, never reorder them.

Needs a YYToolkit with `ExecuteCodeObject` (the fork in `external/YYToolkit`, 85ce5b9+; build it
with `tools/build_yytoolkit.sh`). Older YYToolkit builds make `gmlrt::Ready` fail with "has no
ExecuteCodeObject".

## Files

| Path | What |
|---|---|
| `../include/gml_runtime.hpp` | the client: `GmlRuntimeInterface` and the `gmlrt::` functions |
| `source/GmlRuntime.cpp` | the runtime (CLR start, compile cache, linker, live replacements), created by the first `gmlrt::Init` |
| `source/ClrHost.{hpp,cpp}` | in-process hostfxr host for the self-contained compiler (Windows and Linux) |
| `tests/GmlRuntimeProbe.cpp` | test plugin: a second user next to RunnerCompiler (below) |
| `tests/LiveReplaceProbe.cpp`, `tests/LiveProbe/` | test plugin and VM fixture loose mod for live replacement (below) |
| `tests/LiveContextProbe.cpp`, `tests/livecontext/` | test plugin and per-game checks for the live compile context (below) |
| `tests/FunctionDeclProbe.cpp` | test plugin for functions declared in runtime GML (below) |
| `tests/logs/` | logs of the live-replacement runs |
| `tests/clrhost-test.cpp` | host test: start the compiler runtime outside the game and call its exports |
| `tests/unlink_test.cpp` | host test (ASan/UBSan, CI): unlink round trip over the compiler fixtures, malformed buffers (ROADMAP 68) |
| `build.sh`, `build.bat` | build `build/GmlRuntimeProbe.dll`, `build/LiveReplaceProbe.dll`, `build/FunctionDeclProbe.dll` (and `clrhost-test`) |

`GmlRuntime.cpp` includes `script_hooks.hpp`, so a user's include path needs
`modloader/yyc_interop/include` as well (`build_yytk_plugin.sh` has it).

Users: `compiler/RunnerCompiler` (link mode and its in-process compiler experiment),
`GmlRuntimeProbe`, `LiveReplaceProbe`; the editor's RuntimeBridge attaches with "Apply live"
(ROADMAP 16).

## Live replacement (interface 1.1, ROADMAP 42)

```cpp
std::string err;
int id = gmlrt::ApplyLive("scr_foo", "return argument0 * 10;", err);   // game thread
// ... scr_foo now runs the linked code, from bytecode, native code and compiled code
gmlrt::RevertLive(id, err);                                            // its own body again
```

Scripts go through `gm::Replace` (GmScriptHooks); object events and other `gml_*` code entries
are patched in their `CCode`. Design and results: `compiler/RUNTIME_COMPILER.md`, "Live
replacement".

## Live decompilation (interface 1.2, ROADMAP 68)

```cpp
std::string gml, err; gmlrt::DecompileInfo info;
if (gmlrt::DecompileLive("gml_Object_obj_foo_Step_0", gml, err, &info)) ...   // game thread, VM only
```

The bytecode the VM runs now (a live replacement's if there is one) is copied after validating
the `CCode` and `VMBuffer`, unlinked into a linkable object with the runner's names
(`../include/gmlo_unlink.hpp`, `../include/runner_names.hpp`) and decompiled by the in-process
compiler's `DecompileLive` export (`compiler/GmlObjectCompiler/ObjectDecompiler.cs`) against the
live compile context: it needs that context (not `GMLRT_CONTEXT=datawin`) and never reads a
data.win. A script that another plugin replaced with native code (`gm::Replace`) is refused;
that needs GmScriptHooks 1.4 (`info.replacementsUnknown` is set when the shared hooks are older).
Name sources: `RE/10_vm_and_scripts.md`, "Live decompilation". Offline equivalent:
`GmlObjectCompiler --decompile --profile <p> --names <n> <out> <x.gmlo>`.

## Live replacement test

`LiveReplaceProbe.dll` (one DLL for VM and YYC) runs a fixed plan after 300 object events:
stacking checks, then 100 apply/revert cycles of a script and an event, then a memory and state
report (`probe done: N checks, 0 failure(s)`) in `<game>/live_probe.log`. Options are in
`<game>/live_probe.ini`, `[demo]` (list at the top of the source); `screenshot=1` saves
`live_probe.png` in the game's save folder with the replacements applied (`final=none`: reverted);
`control=1` runs the same frames with no replacement, for the game's own memory growth.

Install, after backing up the install (md5 manifest), `mods/` and the save folder: the fork
YYToolkit (`tools/build_yytoolkit.sh`) and `LiveReplaceProbe.dll` in `mods/aurie`, the current
compiler (`compiler/build/win-x64`) in `mods/tools/compiler`, and the probe as the only
GmlRuntime user (the installed `RunnerCompiler.dll` predated ROADMAP 46 and was moved out for the
2026-12-17 runs).
- **VM (DELTARUNE launcher):** also copy `tests/LiveProbe` to `mods/LiveProbe` (defines
  `lp_value` and appends to `obj_ui_version`'s Draw event). Run the launcher under Proton (no
  `-game`).
- **YYC (Dwarf Eats Mountain):** no fixture; the defaults target `loc` and
  `gml_Object_oGUI_Step_0`. Run under Wine with a private prefix.

Restore everything afterwards and diff against the manifest; the stacking check writes a warning
to `mods/data/GmScriptHooks/logs/`.

## Function declaration test

`FunctionDeclProbe.dll` (one DLL for VM and YYC, ROADMAP 43) runs its plan after 300 object
events: one snippet per construct (call, method value, constructor, static, struct method), a
snippet declaring functions run 50 times, a second snippet calling them, a redeclaration, and an
exception thrown in a declared function. The plan and results are in
`compiler/RUNTIME_COMPILER.md`, "Function declarations". It logs to `<game>/gmlrt_functions.log`
(`probe done: 21 checks, 0 failure(s)`) and writes each linked object's bytes and child script
ids to `<game>/gmlrt_functions/` (the fixtures in `compiler/fixtures/function_decls`). Set
`GMLRT_PROBE_END=1` in the game's environment to make it call `game_end` afterwards, which tests
the runner's shutdown over the grown script table: the process must exit on its own.

Install, after backing up the install (md5 manifest), `mods/`, the root logs and (DELTARUNE) the
save folder: the fork YYToolkit and `FunctionDeclProbe.dll` in `mods/aurie` as the only
GmlRuntime user, and the current compiler (`compiler/build/win-x64`) in `mods/tools/compiler`.
Run the DELTARUNE launcher under Proton (`GMLRT_PROBE_END=1 scripts/dr_game.sh start`) or Dwarf
Eats Mountain under Wine with a private prefix. The game rewrites the root `aurie.log` on every
launch, so back it up too.

## Live compile context (ROADMAP 44)

The owner compiles with names from the running game: it passes a lookup callback to the
compiler's `SetLiveContext` and compiles through `CompileLive`, so names that only loose mods or
plugins add (mod scripts, objects, sprites, sounds, ModHost's `modloader_*`) compile, with their
runtime ids. Only the code generation profile is read from the data.win, once, and cached in
`<game>/mods/cache/gmlrt/`. A compiler without these exports, `Options::liveContext = false` or
`GMLRT_CONTEXT=datawin` give the data.win context. `gmlrt::CompilerInfo()` starts with
`context live` when it is in use. Snippets that name assets compile only on the game thread.
Design: `compiler/RUNTIME_COMPILER.md`, "Live compile context".

## Live compile context test

`LiveContextProbe.dll` (one DLL for VM and YYC) runs the checks in `<game>/gmlrt_livecontext.txt`
after 300 object events (`label|GML body|expected`; `@func:<name>` checks that the body calls
`<name>` directly; format at the top of the source), then a worker-thread compile that must
refuse asset lookups. Log: `<game>/gmlrt_livecontext.log` (`probe done: N checks, 0
failure(s)`); `GMLRT_PROBE_END=1` ends the game afterwards. The check files used are in
`tests/livecontext/`, the logs in `tests/logs/livecontext_*`.

Install, after backing up the install (md5 manifest), `mods/`, the root logs and (DELTARUNE) the
save folder: the fork YYToolkit, `LiveContextProbe.dll` and `ModHost.dll` (for the `modloader_*`
built-ins; `modloader/modhost/build.sh`) in `mods/aurie`, with the probe as the only GmlRuntime
user, the current compiler (`compiler/build/win-x64`) in `mods/tools/compiler`, and the game's
check file as `<game>/gmlrt_livecontext.txt`.
- **VM (DELTARUNE chapter 1, CheatMenu installed):** `tests/livecontext/deltarune_chapter1.txt`.
  Start chapter 1 directly under Proton: `proton run DELTARUNE.exe -game
  'Z:\...\chapter1_windows\data.win' launcher switch_-1 returning_0` (no input needed). For the
  control run set `GMLRT_CONTEXT=datawin`: the mod asset checks must fail.
- **YYC (Dwarf Eats Mountain):** `tests/livecontext/dwarf_eats_mountain.txt`, Wine with a private
  prefix.

## Shared-runtime test

Install the fork YYToolkit, `RunnerCompiler.dll` and `GmlRuntimeProbe.dll` in `mods/aurie`, the
compiler in `mods/tools/compiler`, and `compiler/fixtures/runtime_gml/link_shared.txt` as
`mods/aurie/runnercompiler/link.txt` with `gmlrt_smoke.gml` and `gmlrt_shared.gml`. Aurie loads
`mods/aurie` in name order, so `GmlRuntimeProbe.dll` creates the runtime; rename it
`zzGmlRuntimeProbe.dll` to let RunnerCompiler create it. Results: `<game>/gmlrt_probe.log` ("probe
done: 0 failure(s)", owner, `coreclr.dll` count, compile-cache hit) and
`mods/aurie/runnercompiler/link.log`. Logs of the 2026-12-15 runs are in
`compiler/fixtures/runtime_gml/logs/shared_*` (`compiler/tests/test_gml_runtime.py`).
