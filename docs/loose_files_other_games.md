# Loose files in other GameMaker games (VM and YYC)

How LooseMods serves loose files, assets and GML in GameMaker games other than DELTARUNE, and
what is still missing. This page brings together:

- `RE/11_file_io.md`: where the runner reads files, and the signatures that find those functions;
- `RE/12_yyc_assets_and_code.md`: asset and code replacement on a YYC runner;
- the runtime resolver in `modloader/include/runner_file_io.hpp` (ROADMAP "Done 2026-12-15").

Reference games: **DELTARUNE** (VM runner) and **Dwarf Eats Mountain 1.1.0** (DEM; YYC, GM
2024.14.4.268). Every YYC result comes from that one game (ROADMAP 10). Claims are marked
**verified** (run in game), **static** (read from the binaries) or **untested**.

## 1. Architecture

```
version.dll (bootstrap) ─► AurieCore ─► LooseMods.dll   (ModulePreinitialize, main thread parked)
                                          │
                                          ├─ ResolveFileIo()  runner_file_io.hpp on image_scan.hpp
                                          │    ReadEntireFile ◄─ byte sig + LoadSave.cpp anchor (must agree)
                                          │    GmAlloc        ◄─ first E8 after RER's lea <LoadSave.cpp>
                                          │    FileExists     ◄─ shared callee of the bundle/sandbox exists wrappers
                                          │    CCode list     ◄─ global behind "%d code buffers added"
                                          │
                                          ├─ hook ReadEntireFile ─ data.win (patched), options.ini,
                                          │                        <group>.dat, file_text/bin, buffer_load,
                                          │                        sprite_add, font_add, load_csv … overrides
                                          ├─ hook FileExists ───── files the game does not ship (mods only)
                                          └─ (YYToolkit) audio_create_stream path swap, EVENT_OBJECT_CALL
```

Each part turns on only if its target resolved. The log has one on/off line per part, with the
reason when it is off. Nothing in this path uses a fixed RVA or a DELTARUNE build check.

## 2. Addresses and signatures

RVAs (image base 0x140000000), as resolved by `tools/file_io_sigs.py` and, in game, by
`runner_file_io.hpp`. Both read the signatures from the header, so they use the same rules.

| Function | DEM (YYC) | DELTARUNE (VM) | How it is found |
|---|---|---|---|
| ReadEntireFile | 0x100b8b0 | 0x92c40 | byte signature at func+0x25, plus the string anchor; both must hit exactly one function and agree |
| GmAlloc | 0xefc530 (line 330) | 0x38f430 (line 339) | first `E8` within 40 bytes after RER's `lea rdx, <LoadSave.cpp>` |
| wrapper, bundle → converter | 0x100a7c0 → 0x100ae90 | 0x91a40 → 0x921b0 | `kSigReadWrapper` hit whose `E8` at +0x38 targets RER; converter is not the save-path mapper |
| wrapper, sandbox → converter | 0x100a970 → 0x100b260 | 0x91bd0 → 0x92580 | same, converter references `"Error! not allowing file operation…"` |
| ExistsBundle / ExistsSandbox | 0x1009570 / 0x100ab10 | 0x90270 / 0x91e20 | `kSigExistsWrapper`, classified by converter |
| FileExists (absolute path) | 0x100adc0 | 0x920d0 | the callee both exists wrappers share |
| CCode list head (`.data`) | 0x1b643c0 | 0x8c9ec8 | the one global loaded by the `"%d code buffers added (%d)\n"` loader that `.text` also stores to |
| FOpen (`LoadSaveFOpen.cpp`) | 0x1008bf0 | 0x8e150 | function referencing `\Files\IO\LoadSaveFOpen.cpp` that calls both wrappers |
| RunnerLoadGame (data.win) | 0xf1eff0 | 0xb9230 | only function referencing `"not in bundle"` |
| `audio_create_stream` | 0x1104ff0 | 0x1a4840 | built-in table; at run time YYTK `GetNamedRoutinePointer` |

ReadEntireFile byte signature (function + 0x25, contains no rel32, unique in `.text` of both):

```
48 8B F2 C7 44 24 28 00 00 00 00 48 8B F9 48 C7 44 24 20 00 00 00 00
4C 8B C1 33 D2 B9 E9 FD 00 00 41 B9 FF FF FF FF FF 15
```

String anchor: the only function that takes the address of a string **ending** in
`\Files\IO\Win32\LoadSave.cpp` and also contains `B9 E9 FD 00 00` (`mov ecx, CP_UTF8`) and
`41 B9 00 80 00 00` (`mov r9d, 8000h`). Match the suffix, because the build path differs:
`...\Runner\VC_Runner\` (DELTARUNE) vs `...\Runner\GMS2-Runner-Main\VC_Runner\` (DEM).

Rejected: the 16-byte prologue LooseMods used to check at a fixed RVA
(`40 55 48 83 EC 40 48 8D 6C 24 30 48 89 5D 20 48`). It matches 11 functions in DEM and 14 in
DELTARUNE. GmAlloc's prologue also differs between the two runners, so the old fixed-RVA
`SIG_GM_ALLOC` check would have failed on DEM.

Resolve time in game: about 50 ms on DELTARUNE and 180 ms on DEM (**verified**).

What reaches ReadEntireFile (RE/11 "Per-feature paths", **static**, partly **verified**):
data.win, `.yydebug`, `options.ini`, `ini_open`, `file_text_open_read`, `file_bin_open`,
`load_csv`, `buffer_load` (sync and async), `sprite_add`/`sprite_replace`, `font_add` and audio
groups (`audiogroupN.dat` / `<group>.dat`). **Not** `audio_create_stream`: it converts the path and
hands it to the audio engine, so it needs the path swap on the built-in that LooseMods already does
for `mus\` (ROADMAP 36).

## 3. VM vs YYC

| | VM (DELTARUNE) | YYC (DEM) |
|---|---|---|
| Game code lives in | data.win `CODE`/`VARI`/`FUNC` (bytecode) | the exe (native); data.win has no `CODE`/`VARI`/`FUNC` |
| data.win chunks (**static**) | `… TPAG TGIN CODE VARI FUNC FEAT STRG TXTR AUDO` | `… UILR DAFL EMBI PSEM PSYS TPAG TGIN FEAT STRG TXTR AUDO` |
| `gml_Script_` symbols in the exe (**static**) | 2 | 16,747 |
| File hooks (ReadEntireFile, FileExists) | same code, found by signature (**verified**) | same (**verified**) |
| File override (`options.ini`, game data files) | **verified** | **verified** (`options.ini`, `DEM_loc.json`) |
| File added by a mod | **verified** | resolved; not exercised in game |
| Sprites / texture pages at load | patched data.win served through RER (**verified**) | the same; a LooseModCompiler-patched data.win drew new and replaced sprites (**verified** with a pre-patched data.win, not yet through LooseMods) |
| Sprites at run time | `sprite_add` + `sprite_assign` / `sprite_replace` | the same, from linked bytecode (**verified**) |
| Embedded sounds | data.win patch moving the sound to the default group | moving it out of its group stops the game at load (**verified**); replace it inside `<group>.dat` instead (**verified**, `tools/audiogroup_dat.py`) |
| `SOND.AudioLength` (GM 2024.6+) | not present (2023.6 data.win) | must be updated; ImportLooseMod does not set it (**verified**: old length reported) |
| Streamed music | `audio_create_stream` path swap (**verified**, ROADMAP 36) | the built-in works on YYC (**verified**); the swap hook was not run on DEM |
| Fonts | `FONT` + `TPAG` patch (**untested**) | same chunks present (**static**, **untested**); DEM draws through Scribble |
| New GML code | data.win `CODE` patch (LooseModCompiler) or `gmlrt` | `gmlrt` only (`ExecuteCodeObject`, **verified**) |
| Replace a script with loose GML | data.win `CODE` patch | needs a native thunk that runs linked code (ROADMAP 42); `gm::Redirect` only targets compiled scripts |
| Replace a script with C++ | `gm::Replace` (**verified**) | `gm::Replace` (**verified**) |
| Replace / extend an object event | data.win `CODE` patch; `redirects.txt` via the CCode list | `EVENT_OBJECT_CALL` + linked code (**static**, not built) |
| CCode list | holds every `gml_*` entry | resolves; contents on YYC unchecked, so LooseMods checks the first node's `gml_` name before event redirects use it |

In short: assets need nothing YYC-specific beyond the file hooks, because a YYC data.win is still a
normal asset container. Only code differs: VM games take a data.win patch, YYC games take linked
bytecode at run time.

## 4. Handling plan

### Assets

1. **Load time, both runners:** LooseModCompiler patches a copy of data.win, and the
   ReadEntireFile hook serves it. This is what DELTARUNE uses today. On YYC the round trip
   (empty mod) is byte-identical, and a sprite patch changes only `SPRT`/`TPAG`/`TXTR`.
2. **Embedded sounds:** keep each sound in its own audio group. Rebuild `<group>.dat` with the entry
   replaced (`tools/audiogroup_dat.py replace`), serve it through the RER hook like data.win, and
   set `SOND.AudioLength` in data.win on 2024.6+ formats. Fallback: keep moving the sound to the
   default group, but leave a hidden placeholder `SOND` that still owns the old (group, index).
3. **Streamed `.ogg`:** the existing `mus\` path swap on `audio_create_stream`; nothing to change.
4. **Fonts:** data.win `FONT`/`TPAG` patch on both runners. Test it before calling it supported.
5. **Run time (live editor, plugins):** use the built-ins through YYTK `CallBuiltinEx`
   (`sprite_add`, `sprite_assign`, `sprite_replace`, `sprite_duplicate` for revert,
   `audio_create_stream`), not in-memory `CSprite` or texture structures. Their layout changes
   between runner versions, and the built-ins keep texture pages, bounding boxes and masks
   consistent. For embedded sounds under an existing index, add a remap hook on the audio built-ins
   (`audio_play_sound*`, `audio_sound_length`, …) that swaps in the replacement's handle.

### GML

| Mod content | VM | YYC |
|---|---|---|
| `code\` (loose `.gml` files) | compile into data.win (LooseModCompiler, cached) | the patch has no effect: log it, skip the compile when a mod has only code, and point to `gmlrt` |
| Snippets / new functions | `gmlrt::CompileAndRun` | the same |
| Script replacement, C++ | `gm::Replace` | the same |
| Script replacement, loose GML | data.win patch | ROADMAP 42 (detour thunk into linked code) |
| Event append / replace | data.win patch or `redirects.txt` | `EVENT_OBJECT_CALL` callback that runs linked code (and skips the original for a replace) |

## 5. Per-game runner detection

What can identify the runner, checked on both exes and data.win files (**static**):

| Source | DELTARUNE | DEM | Usable for |
|---|---|---|---|
| PE `VERSIONINFO` | 1.0.0.2 | 1.1.0.0 | nothing: it is the **game's** version, written by the IDE |
| Runner version string in the exe | none (only a `"YoYo Games Runner v%d.%d(%d)[r%d]"` banner format) | none (`2024.14.4.268` appears once, among Scribble's strings: a compiled `GM_runtime_version` constant from game code, not a runner property) | not reliable; at best an opportunistic label |
| data.win `GEN8` version | 2.0.0.0 | 2.0.0.0 | nothing: GM stopped updating it after 2.0 |
| data.win chunk set | has `CODE`/`VARI`/`FUNC` | no `CODE`/`VARI`/`FUNC`; has `UILR`, `PSEM`/`PSYS` | **runner kind** (no `CODE` ⇔ YYC); UTMT derives the format version from these and other chunk details (DELTARUNE 2023.6, DEM 2024.14) |
| `code_is_compiled()` / YYTK `IsYYCRunner` | VM | YYC | runner kind at run time, after YYToolkit is up |
| Build path in strings | `…\Runner\VC_Runner\…` | `…\Runner\GMS2-Runner-Main\VC_Runner\…` | coarse runner-branch hint |
| exe SHA-256 | `b882cc18…04e7ed` | `9a2370be…de37dd` | identifies one exact build of one game |
| PE `TimeDateStamp` / `SizeOfImage` | 0x685e7007 / 0x940000 | 0x6a121636 / 0x2045000 | cheap build ID. For YYC this is the game's link time. For VM it should be the stock runner's link time, shared by every game on that runner (expected; not checked with a second VM game) |

Strategy (proposed; the signature gate is already what LooseMods does):

1. **Signatures are the gate.** Each hook turns on only if its target resolves, and
   ReadEntireFile also needs two independent anchors to agree. This works on unknown games and
   survives game updates, so no part is disabled because a hash is unknown.
2. **Runner kind decides the code path.** In `ModulePreinitialize`, before YYToolkit, read
   data.win's chunk headers (the file is about to be served by the hook anyway): no `CODE` chunk
   means YYC, so `code\` is logged and skipped and only assets are compiled. Cross-check with
   `IsYYCRunner` in `ModuleInitialize` and log a mismatch.
3. **Format version comes from data.win, inside the compiler.** UTMT already detects it when
   LooseModCompiler loads data.win, and the version-specific writes (`AudioLength` on 2024.6+,
   audio-group layout) belong there. The loader does not need the version.
4. **exe SHA-256 is a label, not a switch.** LooseMods logs it (truncated) next to the runner
   kind, and the "Tested builds" table below maps known hashes to the game, runner version and
   what was verified. A known hash only adds "tested build" to the log line, and an unknown one
   only adds "untested build". Logging `TimeDateStamp`/`SizeOfImage` too lets reports group VM
   games by runner build without hashing.
5. **A runner version string is optional.** If a later runner turns out to need version-specific
   handling that signatures cannot detect, read `GM_runtime_version` through `gmlrt` once
   YYToolkit is up, and record what it returns on each runner kind first (**untested**).

Proposed log line:
`runner: YYC (data.win has no CODE), exe 9a2370be…de37dd (PE 0x6a121636/0x2045000), tested build: Dwarf Eats Mountain 1.1.0, GM 2024.14.4.268`

### Tested builds

| Game | Runner | exe SHA-256 | What was verified |
|---|---|---|---|
| DELTARUNE (Steam) | VM, 2023.6 format | `b882cc18…04e7ed` | resolver, file overrides, added files, loose GML with compile cache (ROADMAP 35, Done 2026-12-15), streamed `mus\`/`sounds\` overrides (ROADMAP 36) |
| Dwarf Eats Mountain 1.1.0 | YYC, 2024.14.4.268 | `9a2370be…de37dd` | resolver, file overrides in game; pre-patched data.win sprites; group-file sound replacement; run-time sprite/stream built-ins; `gmlrt` |

## 6. Open items

Tracked in `docs/ROADMAP.md` (5, 10, 42, 49–55). The ones on this path:
- ImportLooseMod's audio-group bug and `AudioLength` (49);
- runner kind and build ID in the LooseMods log, `code\` skipped on YYC (50);
- a sprite mod on DEM through LooseMods end to end, and an added file on YYC (51);
- YYC event append/replace with linked code (52), script replacement with linked code (42);
- the audio remap hook for live sound replacement (53);
- DEM's audio-group reads logged as `-> 0 bytes` (54);
- fonts on both runners (55);
- a second YYC game and runner version (10).
