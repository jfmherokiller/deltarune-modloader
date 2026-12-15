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
| `source/GmlRuntime.cpp` | the runtime (CLR start, compile cache, linker), created by the first `gmlrt::Init` |
| `source/ClrHost.{hpp,cpp}` | in-process hostfxr host for the self-contained compiler (Windows and Linux) |
| `tests/GmlRuntimeProbe.cpp` | test plugin: a second user next to RunnerCompiler (below) |
| `tests/clrhost-test.cpp` | host test: start the compiler runtime outside the game and call its exports |
| `build.sh`, `build.bat` | build `build/GmlRuntimeProbe.dll` (and `clrhost-test`) |

Users: `compiler/RunnerCompiler` (link mode and its in-process compiler experiment),
`GmlRuntimeProbe`; the editor's RuntimeBridge attaches with "Apply live" (ROADMAP 16).

## Shared-runtime test

Install the fork YYToolkit, `RunnerCompiler.dll` and `GmlRuntimeProbe.dll` in `mods/aurie`, the
compiler in `mods/tools/compiler`, and `compiler/fixtures/runtime_gml/link_shared.txt` as
`mods/aurie/runnercompiler/link.txt` with `gmlrt_smoke.gml` and `gmlrt_shared.gml`. Aurie loads
`mods/aurie` in name order, so `GmlRuntimeProbe.dll` creates the runtime; rename it
`zzGmlRuntimeProbe.dll` to let RunnerCompiler create it. Results: `<game>/gmlrt_probe.log` ("probe
done: 0 failure(s)", owner, `coreclr.dll` count, compile-cache hit) and
`mods/aurie/runnercompiler/link.log`. Logs of the 2026-12-15 runs are in
`compiler/fixtures/runtime_gml/logs/shared_*` (`compiler/tests/test_gml_runtime.py`).
