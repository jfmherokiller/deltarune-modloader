# 13. UNDERTALE (GameMaker: Studio 1.4) vs our runner anchors

Scanned with `python3 tools/runner_scan.py <game dir>` (2026-12-15), against DELTARUNE (VM, x64)
and Dwarf Eats Mountain (YYC, x64, GM 2024.14.4.268). Steam UNDERTALE build: `UNDERTALE.exe`
linked 2017-07-19, `data.win` bytecode 16.

## What the game is

| | UNDERTALE | DELTARUNE | Dwarf Eats Mountain |
|---|---|---|---|
| Runner | GMS 1.4 "C++ Core Runner" (hudson GMRed build) | GM 2.x+ VM | GM 2024.14 YYC |
| Arch | **x86 (32-bit)** | x64 | x64 |
| Imports `VERSION.dll` | yes | yes | yes |
| data.win | bytecode 16, CODE chunk (VM) | bytecode 17, CODE (VM) | bytecode 17, no CODE (YYC) |
| Graphics | Direct3D 9 (`d3dx9_43.dll`) | D3D11 | D3D11 |

data.win chunks are the 1.4 set: no `FEDS ACRV SEQN TAGS EMBI TGIN FEAT` (2.3+ only).

## Anchor strings (count in the exe; 1 = usable)

| Anchor | Used by | UT | DR | DEM |
|---|---|---|---|---|
| `\Files\IO\Win32\LoadSave.cpp` | LooseMods ReadEntireFile | 1 | 1 | 1 |
| `\Files\IO\LoadSaveFOpen.cpp` | FOpen | 1 | 1 | 1 |
| `Error! not allowing file operation with filename '%s'.\n` | ModHost sandbox mapper | **0** | 1 | 1 |
| `Error! not allowing save with filename '%s'` | (1.4 wording of the same check) | 1 | 0 | 0 |
| `not in bundle` | RunnerLoadGame | **0** | 1 | 1 |
| `%d code buffers added (%d)\n` | CodeListHead | **0** | 1 | 1 |
| `Fini\n` | Register_AllBuiltinFunctions | 1 | 1 | 1 |
| `DoCall :: Execution Engine type error` | vm_hooks.hpp | 1 | 1 | 1 |
| `script call = %s\n`, `script = %s\n` | vm_hooks.hpp | 1 | 1 | 1 |
| `audio_create_stream` | .ogg override hook | 2 | 2 | 2 |
| `@@GlobalScope@@` | YYTK | 1 | 1 | 1 |

`tools/file_io_sigs.py` finds nothing in UNDERTALE.exe: every byte signature and the RIP-relative
LEA scan are x64-only.

## What this means

- **None of our binaries can load into UNDERTALE.** `version.dll`, AurieCore and YYToolkit are all
  x64, and the game is a 32-bit process. Aurie/YYTK (current versions) also assume the 2.3+
  runner structures (CInstance, RValue layout, YYObjectBase, CScript), which 1.4 doesn't have.
- **The proxy idea still applies:** the exe imports `VERSION.dll`, so a 32-bit build of the thin
  bootstrap would be loaded the same way.
- **Most string anchors exist,** so x86 resolvers could be written the same way (string ->
  code reference -> function). On x86 the reference is an absolute `push/mov imm32`, not a
  RIP-relative LEA, so the scanner needs an x86 variant, and there is no `.pdata` for function bounds.
  Three anchors need 1.4 replacements: the sandbox message (use the "not allowing save" wording),
  RunnerLoadGame and the code list.
- **Offline data.win modding already works:** UndertaleModTool/UndertaleModLib (which our
  LooseModCompiler is built on) fully supports bytecode 16, so loose-GML compilation into a copy of
  data.win is the same pipeline. Only the in-process part (handing the rebuilt data.win to the
  runner, hooks, runtime GML, ModHost) is missing. A GMS 1.4 runner also accepts `-game <path>`,
  which could replace the in-process handover.

Related: research card t_d3e0b33f (running UNDERTALE inside DELTARUNE).

## Follow-up (2026-12-17, ROADMAP 56)

- Structures, addresses and the 1.4 replacement anchors: `RE/14_undertale_structures.md`. Every
  missing anchor above has a 1.4 replacement: `"RunnerLoadGame: %s\n"`, the CCode RTTI vtable
  writers for the code list, and the save-mapper string, which ends in `\n`.
- Port base and family matrix: `docs/runner_families.md`. Upstream Aurie has an x86 build; YYToolkit
  Next unloads itself on UT (no `YYRunnerInterface`), so the runtime layer goes through our own
  family layer instead.
- Start check: the vanilla game runs under Proton (Proton-CachyOS, a fresh private prefix,
  `proton run UNDERTALE.exe` with `SteamAppId=391540`). It opens a 640x480 `UNDERTALE` window in
  about 2 minutes on first prefix creation. The install was not modified.
