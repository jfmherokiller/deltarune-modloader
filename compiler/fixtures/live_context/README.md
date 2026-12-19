# Live compile context fixtures (ROADMAP 44)

Snippets for `compiler/tests/test_gml_live_context.py`, which compiles them (with the other
runtime fixtures) both against the data.win and through the live compile context with the
data.win's names standing in for the runner's (`GmlObjectCompiler --live`), and requires the same
objects.

| Folder | Compiled against | What it names |
|---|---|---|
| `common/` | every game | built-ins, constants, ModHost's `modloader_data_dir`, a declared function, a constructor, a struct method |
| `deltarune_launcher/` | DELTARUNE launcher data.win (VM, GMS 2023.6) | one asset of each kind, an audio group, a game script call and a script as a value |
| `dwarf/` | Dwarf Eats Mountain data.win (YYC, GMS 2024.14, asset references) | the same for Dwarf |

The in-game checks (names that only a loose mod adds) are in
`modloader/gml_runtime/tests/livecontext/`.
