# function_decls: functions declared in runtime GML (ROADMAP 43)

Fixtures for `compiler/tests/test_gml_functions.py`, from the 2026-12-19 runs of
`modloader/gml_runtime/tests/FunctionDeclProbe.cpp` (`compiler/RUNTIME_COMPILER.md`, "Function
declarations").

| Path | What |
|---|---|
| `src/gml_GlobalScript_gmlrt_<n>.gml` | the probe's snippets under the names the runtime gave them, in compile order (the test checks they match the probe source) |
| `objects_vm/`, `objects_yyc/` | `GmlObjectCompiler` output for them against the DELTARUNE launcher data.win (2023.6, VM) and Dwarf Eats Mountain's (2024.14, YYC) |
| `linked_vm/`, `linked_yyc/` | what the in-game linker produced: `<label>.bin` linked bytecode, `<label>.txt` the child scripts (id, entry offset, name) |
| `logs/` | the probe logs (21 checks each) |

Regenerate the objects after a compiler change (same names, same order, one context per game):

```sh
dotnet build -c Release compiler/GmlObjectCompiler -o compiler/build/gmlobj
compiler/build/gmlobj/GmlObjectCompiler <DELTARUNE>/data.win compiler/fixtures/function_decls/objects_vm \
    $(for i in 0 1 2 3 4 5 6 7 8; do echo compiler/fixtures/function_decls/src/gml_GlobalScript_gmlrt_$i.gml; done)
# same with Dwarf Eats Mountain's data.win into objects_yyc
```

The linked bytes and logs come only from a live run (`modloader/gml_runtime/README.md`,
"Function declaration test").
