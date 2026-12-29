# GameMaker runner families and the base for a 32-bit port (ROADMAP 56)

How the modloader can support GameMaker runners other than the 2.3+ x64 ones it was built on,
starting with UNDERTALE (GMS 1.4, 32-bit). The evidence comes from static analysis only (IDA 9.1)
plus one vanilla start check of UNDERTALE under Proton.

- UNDERTALE structures, addresses and anchors: `RE/14_undertale_structures.md` (resolver script
  `tools/ida/ida_gm14_resolve.py`). Anchor-string scan: `RE/13_undertale_runner.md`.
- DELTARUNE (VM x64): `RE/03`, `RE/04`, `RE/09`, `RE/10`, `RE/11`. Dwarf Eats Mountain (YYC x64):
  `docs/mod_storage.md`, `docs/yyc_il2cpp.md`, `RE/12`.
- Addresses are VAs with the default image base: `0x400000` for UNDERTALE.exe, `0x140000000` for
  DELTARUNE.exe and Dwarf Eats Mountain.exe.

## Recommendation

Build the port on **upstream Aurie x86 plus a thin runner-family layer of our own**. Do not port
YYToolkit to GMS 1.4, and do not use YYToolkit Legacy.

1. **Aurie: use it on x86 as it is.** Aurie 2.0.2, the version we ship for x64, has an official
   `AurieCore-x86.dll` in its GitHub release, and its project has Win32 configurations. The hook
   API we use (`MmCreateHook`/`MmRemoveHook`/`MmHookExists`, `ObCreateInterface`/`ObGetInterface`,
   `MdpGetImagePath`) is the same on both architectures. Not yet verified: whether it loads under
   Proton through our bootstrap. Our `NtQueryInformationThread` Wine fix uses MinHook, which also
   supports x86 (`hde32`). Card 57 tests this.
2. **YYToolkit Next cannot start on UNDERTALE.** Upstream also ships `YYToolkit-x86.dll`, and
   our fork compiles for i686 without errors (all 14 translation units with clang-cl,
   2026-12-17; not linked, because the local MSVC sysroot has only x86_64 libraries). The problem
   is the runner, not the architecture:
   - YYTK's init needs `YYRunnerInterface`. `MI_Aurie.cpp` unloads YYTK when
     `Zeus::FindRunnerInterfaceHookpoint` fails. Its x86 pattern has 0 hits in UNDERTALE.exe,
     which has no extension runner interface at all (no `YYExtensionInitialise` string).
   - Most of the later Zeus-x86 steps fail on UT too. `FindScriptData` needs `@@CopyStatic@@`,
     the VM variant of `GetBuiltinInformation` expects `movsxd`, the function-array finder needs
     the runner interface, and the built-in entry size is wrong (RE/14 has the table).
   - Every YYTK type is 2.3-shaped: `RFunction` entries with a name pointer, 1D arrays, the method
     kind, structs, and the 2023+ `CInstance`. Upstream lists GM 1.4 as unsupported (❌) for
     YYTK Next.

   Making YYTK work on 1.4 would mean a second resolver and a second set of type headers inside
   the fork. Upstream would probably not take it, and every plugin built against YYTK headers
   would still see the wrong types.
3. **YYToolkit Legacy (tags up to v2.x, branch `legacy`)** claims GM 1.4 and x86 support ("supported,
   unreliable"). Three of its x86 patterns match UNDERTALE.exe exactly once: Code_Execute
   `8A D8 83 C4 14 80 FB 01 74`, `Code_Function_GET` `8B 44 24 04 3B 05 ?? ?? ?? ?? 7F`, and the
   script call `8B ?? 05 60 79 FE FF ?? E8`. It does not run on Aurie, it has its own injector and
   a different plugin API, and it has been unmaintained since 2023. Using it would split every
   plugin across two APIs.
4. **Our own layers already work like a family layer.** The YYTK surface our code calls is small.
   Across `yyc_interop`, `modhost`, `loosemods`, `gml_runtime`, `include/` and `editor/runtime`,
   the calls are `CreateCallback` (12), `CallBuiltin` (12), `CallBuiltinEx` (10),
   `GetGlobalInstance` (8), `GetBuiltin` (6), `QueryVersion` (4), `GetScriptData` (4),
   `GetNamedRoutineIndex` (2), and one call each to `SetBuiltin`, `IsYYCRunner`, `HasFeature`,
   `GetVariableSlot`, `GetNamedRoutinePointer`, `GetInstanceObject`, `GetInstanceMember`,
   `GetBuiltinVariableIndex`, `ExecuteCodeObject`, `EnumInstanceMembers` and `CallGameScript`.
   Our hooks (`vm_hooks.hpp`, `runner_file_io.hpp`, ModHost's `Function_Add`/sandbox hooks)
   already resolve by strings, not through YYTK. RE/14 found every anchor they need on UT
   (some through 1.4 replacements).

So the plan is:

- `runner_family.hpp` (shared header): detects the family at run time and holds per-family
  offset tables for CCode, VMBuffer, VMExec, frame, CScript, built-in entry and RValue kinds.
  The Python tools read the same constants.
- A small **GmCore** interface: the YYTK subset above as one Aurie interface per process, like
  `GmScriptHooks`/`GmlRuntime`. On 2.3+ x64 it forwards to YYTK, so DELTARUNE and DEM do not
  change. On 1.4 x86 it is native, from RE/14: `Code_Function_Find` + `the_functions` for
  built-ins, a `Code_Execute` detour for the object-call/frame callbacks, `g_pGlobal`,
  `Variable_GetValue_Direct`/slots, `Script_Data`, and `VM::Exec` in place of
  `ExecuteCodeObject`.
- `image_scan.hpp` gains x86 code references (absolute imm32) and function bounds without
  `.pdata`. The anchor tables gain the 1.4 entries.

DELTARUNE/DEM code paths keep using YYTK, so nothing that works now has to move.

## Local coverage (do not buy/download)

`python3 tools/runner_scan.py --sweep <roots>` over both Steam libraries (215 + 16 installed apps)
and the local non-Steam games folder found exactly three GameMaker games (no Linux/macOS GameMaker builds either):

| Family | Arch | Kind | Bytecode | Game | Runner evidence |
|---|---|---|---|---|---|
| 1.4 | x86 | VM | 16 | UNDERTALE (linked 2017-07) | banner `YoYo Games Runner v1.0(999)[r32908]`, `hudson\GMBase\GMRed` source paths, D3D9 (`d3dx9_43.dll`) |
| 2022.8-2023 | x64 | VM | 17 | DELTARUNE (linked 2025-06) | `FEAT`/`TGIN`/`EMBI`, no `UILR`, no `PSEM`; UTMT reads it as 2023.6 format; D3D11 |
| 2024+ | x64 | YYC | 17 | Dwarf Eats Mountain (2026-05) | `UILR`/`PSEM`/`PSYS`, `2024.14.4.268` in the exe; D3D11 |

There is no local game for **GMS2 2.0-2.2** (x86 or x64) or **2.3-2022.6**. Everything about those
families below comes from public sources and is unverified.

All three games import `VERSION.dll`, so the proxy can load in each of them.

Family rule used by the sweep (`FAMILIES` in `tools/runner_scan.py`):
bytecode ≤ 16 → 1.4; bytecode 17 without `SEQN`/`TAGS`/`FEDS` → 2.0-2.2; with them → 2.3+;
`FEAT` (2022.8+) → 2022.8-2023; `UILR` or a 2024+ version string → 2024+. `PSEM`/`PSYS` (2023.2+)
are not a usable marker: DELTARUNE's data.win has neither.

## Family matrix

| | GMS 1.4 | GMS2 2.0-2.2 | 2.3-2022.6 | 2022.8-2023 | 2024+ |
|---|---|---|---|---|---|
| Local game | UNDERTALE | none | none | DELTARUNE | Dwarf Eats Mountain |
| Windows runner arch | x86 | x86 and x64 (x64 from 2.2-era IDE option; unverified) | x64 | x64 | x64 |
| data.win bytecode | 14-16 | 17 | 17 | 17 | 17 |
| Graphics | D3D9 | D3D11 | D3D11 | D3D11 | D3D11 |
| YYRunnerInterface | no | yes (extension interface; unverified) | yes | yes | yes |
| Structs/methods | no | no | yes | yes | yes |
| Arrays | 2D, copy-on-write | 2D (unverified) | 1D of RValue, nested | 1D | 1D |
| YYTK Next support (upstream table) | ❌ | 🟠 limited | ✅ | ✅ | ✅ |
| Our support today | offline data.win only | none | untested | full (VM) | full (YYC) |
| `YYObjectBase` variable map | n/a | ? | ? | `+0x48` | `+0x08` |
| Array elements / length | n/a | ? | ? | `+0x90` / `+0xA4` | `+0x08` / `+0x24` |
| `CInstance` → `CObjectGM*` (name) | n/a | ? | ? | `+0x90` | `+0x88` |

The memory-layout rows were read live from the running games (2026-12-29,
`python3 RE/cheatengine/gm_layout.py <pid>`). Both families keep `{flags, id, object_index}` at
`CInstance+0xB0` and x/y at `+0xE8`/`+0xEC`. The in-process layers go through YYToolkit and do not
depend on these offsets; the external tools (PINCE's Dissect GameMaker, `RE/cheatengine`) calibrate
them on the running game, so `?` columns are expected to work but are untested.

## What our layers depend on, per runner

Status words: CONFIRMED = read from decompiler/disassembly. The UT column is from
`RE/14_undertale_structures.md`, which has the evidence excerpts.

### RValue

| | UNDERTALE (1.4 x86) | DELTARUNE / DEM (x64) |
|---|---|---|
| Size / layout | 16: payload +0 (8), flags +8, kind +12 (& 0xFFFFFF) | same (`RE/03`) |
| Kinds | 0 real, 1 string, 2 array, 3 ptr, 5 undefined, 6 object, 7 int32, 0xA int64, 0xD bool, 0xE iterator; **no 12 (method)** | adds method (12), struct objects, refs |
| String | `RefString {char* +0, ref +4, size +8}` | `RefString` (pointer-sized fields) |
| Array | `{ref +0, rows{len,items}* +4, owner +8, rowCount +0x10}` 2D copy-on-write | `RefDynamicArrayOfRValue`, 1D |
| Free | `FREE_RValue__Pre` `0x407CF0` (cdecl); COPY inlined | runner-interface `FREE_RValue`/`COPY_RValue` wrappers |

A shared `RValue` struct works for scalars and strings. Arrays need a per-family accessor.

### Instances and globals

| | UNDERTALE | DELTARUNE |
|---|---|---|
| Base class | `YYObjectBase` (RTTI vtable `0x6DC378`, ctor `0x440AB0` thiscall) | `YYObjectBase` (ctor `0x14007C4A0`) |
| Variable storage | `RValue* slots` at `+4`, index = VARI id - 100000; `GetSlot` `0x442330` (thiscall) | slot/hash-map variants (`RE/07`) |
| CInstance id / object_index | `+0x60` / `+0x64` | 2023 layout (YYTK `CInstance`) |
| Global instance | `g_pGlobal` `0x80894C` | via YYTK `GetGlobalInstance` |
| Instance by id | inline hash, buckets `*0x7B54CC`, mask `0x7B54D0` | `RE/08` |

### Code, scripts and the VM

| | UNDERTALE | DELTARUNE (VM) | DEM (YYC) |
|---|---|---|---|
| CCode | ctor `0x53C0D0`; `+0x50` VMBuffer, `+0x5C` name, `+0x60` index, `+0x64` native fn record, `+0x70`/`+0x74` locals/argc | ctor `0x1401BABD0` (0xB8 bytes); `+0x68` VMBuffer, `+0x80` name, `+0x88` index, `+0xA0`/`+0xA4` locals/argc | `+0x90` compiled fn, `+0x68` VMBuffer for bytecode (`docs/yyc_il2cpp.md`) |
| Code list | head `0xA26324` (prepend); anchor: CCode RTTI vtable writers | head `0x1408C9EC8`; anchor `"%d code buffers added (%d)\n"` | same anchor |
| VMBuffer | 0x1C bytes: `+4` length, `+0x10` bytecode, `+0x14` handlers, `+0x18` pc→index | 0x30 bytes: `+8` length, `+0x18` bytecode | as DR |
| CScript / lookup | `+8` CCode*, `+0x14` name; `Script_Data` `0x479660`, array `0x8099B4` | YYTK `GetScriptData` | YYGMLFuncs table (`tools/yyc_dump.py`) |
| VM::Exec | `0x553F30`, cdecl, 9 args; no arg padding/copy-back | `0x1401CFCF0`, 9 args, pads + copies back | n/a |
| VM_PushFrame | `0x552E50` cdecl `(CScript*, argc, args, vm, locals, a6)`; frame 0x44 bytes at `args-0x44`, no magic | frame 0x78 bytes at `args-0x78`, magic `0xAABBCCDD` | n/a |
| Handler table | `0x7B88F0`, 32 entries, `[0x19]` DoCall `0x5531E0`, `[0x1C]` ret `0x54D930`, `[0x1D]` exit `0x54DF70`; handler ABI cdecl `(instr, sp, operands, vm)` | same table shape; ret `0x1401CD6F0`, DoCall `0x1401CC280` | n/a |
| VM_PopFrame | `0x54DCB0` cdecl `(sp, vm)` | `0x1401D4810` | n/a |
| `exit` result | real 0 | undefined | n/a |
| VMExec holds CCode* | no (name at `+0x30`, VMBuffer at `+0x28`) | yes | n/a |
| Code_Execute | `0x53E760` cdecl `(self, other, CCode*, RValue* result, flags)`; calls VM::Exec with argc 0 | `0x1401BBC90`; 4th arg = result | same shape, compiled-fn branch |

The VM design is the same as 2.3: a threaded handler table, push/pop frames, and the same
anchor strings. What differs per family is offsets and conventions, not the hook points.

### Built-ins and registration

| | UNDERTALE | DELTARUNE | DEM |
|---|---|---|---|
| Table entry | **80 bytes**: `char name[64]` inline, fn `+0x40`, argc `+0x44` | 24 bytes: `const char*` name, fn `+8`, argc `+0x10` | as DR |
| Table pointer | `0xA2630C` (count `+4`, capacity `+8`), realloc by 500 | `0x1408C9E40` | `0x141E8AC80` |
| `Function_Add` | `0x53B560` cdecl `(name, fn, argc, flag)`; no duplicate check | `0x1401BAA10` | `0x14100BC80`; YYErrors on duplicates |
| Lookup | `Code_Function_Find` `0x53B710`, linear `strcmp` | `0x1401BA8B0`, linear | `0x14100BA20`, hash map |
| Register_AllBuiltinFunctions | `0x593390` (`"Fini\n"`), from the GEN8 pre-scan `0x477070` | `0x1401FFD90` | `0x140F93DB0` |
| Built-in ABI | cdecl `fn(result, self, other, argc, args)` | x64 `fn(result, self, other, argc, args)` | same |
| Built-in variables | `Variable_BuiltIn_Add` `0x40EFC0`, table `0x7DF340` (16-byte entries), max 500 | YYTK `GetBuiltinVariableIndex` | same |

ModHost's mod-storage built-ins can be added on UT at the same point as on x64 (after
`Register_AllBuiltinFunctions` returns). Lookup is linear, so a late add is still found by name.

### File IO and game loading

| | UNDERTALE | DELTARUNE | DEM |
|---|---|---|---|
| ReadEntireFile | `0x44A4E0` cdecl `(utf8 path, int* size)` (LoadSave.cpp referrer with `CP_UTF8` + `setvbuf 0x8000`) | `0x140092C40` | `RE/11` |
| Allocator | `MemoryManager::Alloc` `0x693100` cdecl `(size, file, line, clear)` | GmAlloc (`RE/11`) | |
| Save-path mapper | `0x44AAB0`; `"Error! not allowing save with filename '%s'\n"` | `0x140092580`; `"...file operation with filename '%s'.\n"` | `0x14100B260` |
| RunnerLoadGame | `0x4781B0`; `"RunnerLoadGame: %s\n"` (no `"not in bundle"`) | `0x1400B9230` | |
| Game path | WinMain builds `<exe dir>\data.win`; `-game <path>` in `0x5924A0` | launcher/`-game` per chapter | |

### Graphics

UT uses D3D9: device creation `0x4CC380`, `IDirect3DDevice9*` at `0xA24058`, Present wrapper
`0x4CBBD0` (vtbl `+0x44`). Our only graphics use today is the GML `screen_save`, so D3D9 matters
only for later overlay work (Runner Studio/CheatMenu UI drawn natively). The GML draw built-ins
work the same way on both.

### Calling conventions (x86)

- cdecl: `VM::Exec`, `VM_PushFrame`, `VM_PopFrame`, opcode handlers, `Code_Execute`,
  `Function_Add`, built-ins, `ReadEntireFile`, `MemoryManager::Alloc`, `Script_Data`,
  `Variable_GetValue_Direct`. Hex-Rays shows some of them as `__usercall` with one extra saved
  register; the push counts at the call sites give the real argument lists.
- thiscall: `YYObjectBase` methods (`GetSlot`), the `CCode`/`CInstance` constructors,
  `VMBuffer::Prepare`.
- No fastcall was found on any path we use.

Detours must declare the exact convention. On x64 everything is the one Microsoft convention, so
existing code never had to state it. Per-family function-pointer typedefs belong in
`runner_family.hpp`.

## GMS2 before 2.3 and 2.3-2022.6 (unverified)

There is no local game for either family, so nothing here is evidence. The expectations:

- 2.0-2.2 Windows runners exist for both x86 and x64. They have `YYRunnerInterface` but no
  structs/methods, and the built-in table probably already uses name pointers. YYTK Next lists
  2.x as "limited". GmCore would forward to YYTK where it works and fall back to the native
  family path where it does not.
- 2.3-2022.6 is what YYTK Next was designed for, so it should work the same way as DELTARUNE.

Neither family gets a card until a game is available (ROADMAP 63).

## ROADMAP changes

56 is done. 57-62 keep their scope and cards; their texts now carry these findings (Aurie x86 as
the base, GmCore in 60, the 1.4 anchors in 58, VM::Exec in place of `ExecuteCodeObject` in 61).
63 is new: the missing families, to be done when a game for them is available.
