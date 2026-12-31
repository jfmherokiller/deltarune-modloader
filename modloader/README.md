# DELTARUNE mod loader (native Windows)

Drop-in: no exe patching, no data.win edits. The loader is split into layers:

| Layer | File | What it does |
|---|---|---|
| Bootstrap proxy | `version.dll` (`src/bootstrap.c`) | Loads AurieCore before any game code runs. That is all it does, like BepInEx's Doorstop |
| Aurie | `mods\native\AurieCore.dll` | Module loader; maps `mods\aurie\*.dll` |
| YYToolkit | `mods\aurie\YYToolkit.dll` | GameMaker runtime access (fork, `external/YYToolkit`) |
| LooseMods | `mods\aurie\LooseMods.dll` (`loosemods/`) | The loose-mod features below: file overrides, loose GML/sprites/sounds, `redirects.txt`, the Wine chapter-relaunch fix |
| ModHost | `mods\aurie\ModHost.dll` (`modhost/`) | Plugin host for `mods\plugins\` |

All game modification happens in Aurie modules, which use Aurie's hooks and YYToolkit. The proxy
keeps only what has to run before AurieCore exists; see "Bootstrap proxy" below.

## Build

```
build.bat / build.sh               → build\version.dll   (bootstrap proxy; MSVC /MT or clang-cl, only imports KERNEL32)
loosemods\build.bat / build.sh     → loosemods\build\LooseMods.dll
modhost\build.bat / build.sh       → modhost\build\ModHost.dll
```

`build.sh` variants are the Linux builds (clang-cl + lld-link, see docs/linux.md).

## Install / uninstall

Copy `build\version.dll` next to `DELTARUNE.exe` and the release's `mods\` folder (AurieCore,
YYToolkit, LooseMods, ModHost) next to it. Without `mods\` the DLL loads but does nothing.
Uninstall = delete `version.dll`.
Wine/Proton additionally needs `WINEDLLOVERRIDES="version=n,b"` as a Steam launch option, or run
`python3 tools/proton_setup.py` once (per-exe override in the game's Proton prefix). See
[`docs/linux.md`](../docs/linux.md).

## Mods folder

```
DELTARUNE\
  version.dll
  mods\
    modloader.ini          optional settings
    load_order.txt         optional explicit load order (see below)
    modloader.log          written by the proxy and LooseMods ([loosemods] lines)
    native\ aurie\ plugins\ tools\   framework folders, not mods
    cache\                 loose-GML compile cache (safe to delete)
    config\ data\          mod storage: settings and saved files (see "Mod storage")
    MyMod\
      chapter1_windows\lang\lang_en.json    ← replaces the game's file
      chapter2_windows\options.ini
      redirects.txt                         ← optional script redirects
    _DisabledMod\          ← '_' or '.' prefix = ignored
```

* **Load order** is deterministic. Mods named in `mods\load_order.txt` (one folder name per
  line, `#` comments, case-insensitive) load first, in that order. Every other enabled mod
  follows alphabetically by folder name (ordinal, case-insensitive, the same on every
  machine and locale). **Later mods win**: file overrides and full `.gml` replacements come
  from the last mod that has them, and patches are applied in this order, each on top of the
  previous. `modloader.log` prints the final order (`mod #0`, `#1`, …), and names in
  `load_order.txt` that aren't installed are logged and ignored. Within one mod,
  `all_chapters\` applies before `chapterN_windows\`, and files are processed in name
  order.
* **File overrides**: any file the runner reads through `ReadEntireFile` from inside
  the install folder can be replaced by the same relative path under
  `mods\<Mod>\`. The last mod in the load order wins. This covers
  each chapter's `data.win`, `lang\*.json`, `options.ini`, and `audiogroup*.dat`.
  A mod can also **add** files the game does not ship: LooseMods hooks the runner's
  `FileExists` too, so `file_exists`, `buffer_load`, `sprite_add`, `file_text_open_read` and
  the other loaders find a file under `mods\<Mod>\` at its game-relative path.
  Streamed `.ogg` audio is opened by the audio engine, not `ReadEntireFile`; it has its own
  override path, see "Streamed music and sounds" below.
* **Script redirects** (`redirects.txt`): `target = substitute`, one per line, `#` comments.
  When the game runs `target`, it runs the already-compiled `substitute` instead. Both must
  exist in the running chapter's data.win. Names are the `code/` dump names. When several mods
  redirect the same target, the later mod wins and the log has a `redirect conflict` line.
  - Object events, e.g. `gml_Object_obj_ui_version_Draw_0`, go through YYToolkit's
    `EVENT_OBJECT_CALL`.
  - Scripts, e.g. `gml_Script_down_p`, go through `yyc_interop/include/script_hooks.hpp`.
    That also catches script-to-script calls, which never pass through `Code_Execute`.

`modloader.ini`:

```ini
[loader]
enabled=1                         ; 0 = the proxy loads nothing
bootstrap=native\AurieCore.dll    ; what the proxy loads, relative to mods\
aurie_timeout_ms=30000            ; resume the game ourselves if Aurie has not
aurie_console=0                   ; 1 = keep Aurie's console window
log_files=0                       ; LooseMods: 1 = log every file read (research)
log_scripts=0                     ; LooseMods: 1 = log each code entry / script the first time it runs, 2 = only mod code (see "Checking that your code runs")
;utmt_cli=                        ; LooseMods: loose GML compiler override
gml_timeout_ms=300000             ; LooseMods: compiler timeout
gml_cache=1                       ; LooseMods: 0 = always recompile loose GML (env DR_GML_CACHE overrides)
```

## Loose GML, sprites and sounds (no xdelta, no rebuilt data.win)

```
mods\<Mod>\chapter2_windows\code\gml_Object_DEVICE_MENU_Draw_0.gml   decompiled GML (UTMT code entry name)
mods\<Mod>\chapter2_windows\sprites\spr_heart_0.png                   replace frame 0 of spr_heart
mods\<Mod>\chapter2_windows\sprites\spr_mything_0.png ... _3.png      new sprite (frames from 0, no gaps)
mods\<Mod>\chapter2_windows\sprites\spr_mything.origin.txt            "x y" origin for a new sprite (default 0 0)
mods\<Mod>\chapter2_windows\sounds\snd_menumove.ogg                   replace a sound (.ogg or .wav)
mods\<Mod>\chapter2_windows\sounds\snd_mynew.ogg                      new sound, usable as snd_mynew in GML
mods\<Mod>\code\... sprites\... sounds\...                            launcher (root data.win)
mods\<Mod>\mus\legend_altered.ogg                                     replace streamed music (see below)
```

`mods\<Mod>\all_chapters\` has the same layout and is applied to every `chapterN_windows`
data.win (before that chapter's own folder).

### Replacing a sprite (step by step)

1. **Find its name.** Install `mods_examples/SpriteInspector` (copy it into `mods\`) and press
   **F9** in game. Every sprite on screen gets a yellow label (`spr_city_mice_bell [0/2]`
   = frame 0 of 2), and a panel lists the room and the unique names. **Shift+F9** copies
   that list to the clipboard. Disable the mod again (`_SpriteInspector`) when you're done.
2. **Get the original frames** into your mod, already named correctly:
   ```
   mods\tools\export_sprites.bat 2 MyMod spr_city_mice_bell
   mods\tools\export_sprites.bat 1 MyMod spr_krisd*          (wildcards work)
   ```
   This writes `mods\MyMod\chapter2_windows\sprites\spr_city_mice_bell\spr_city_mice_bell_0.png`,
   `_1.png`, and so on. It never overwrites files, and it suggests close names if one
   doesn't exist. Subfolders under `sprites\` are optional; flat files work the same.
3. **Edit the PNGs.** Keep the file names and, ideally, the size.
4. **Start the game** and read `mods\modloader.gml.log`:
   ```
   [DR] sprite spr_city_mice_bell: replacing frame(s) _0.._1 of 2 (MyMod)
   ```
   Mistakes are reported there instead of silently doing nothing:
   - a misspelled name, which would create an unused new sprite: *"did you mean …?"*;
   - frames past the original count with a gap (the sprite is skipped), or without one (a
     warning, because the game's code may never show extra frames);
   - a frame whose size differs from the original, which may look shifted;
   - PNGs in a wrongly named folder (e.g. `Sprite\` from a UTMT export).
   New sprites (a name the game doesn't have) need frames `_0`, `_1`, … with no gaps. Add
   `<name>.origin.txt` to set their origin, which also marks the new name as intentional.

### Patching instead of replacing

Full `.gml` files replace a script entirely (a later mod wins). To change *part* of a script, so that
several mods can touch the same one, put a patch next to it in `code\`. Patches are applied
after all full replacements, in mod load order, on top of whatever the script is at that
point (decompiled with UTMT):

| File | Effect |
|---|---|
| `<entry>.append.gml` | code added at the end |
| `<entry>.prepend.gml` | code added at the start |
| `<entry>.patch` | `>>> find` / `>>> replace` / `>>> end` blocks (see below) |
| `*.diff` | `git diff` / unified diff output against decompiled GML (`+++ b/<entry>.gml`). Each hunk is applied at the nearest match to its `@@ -N` line (like `git apply`), with indentation ignored for matching and kept from the diff |

```
>>> find
if (quit_timer >= 1)
>>> replace
draw_text(8, 452, "hello");
if (quit_timer >= 1)
>>> end
```

`find` matches whole lines and ignores indentation. Every match is replaced; use `>>> find first` for only the first,
or `>>> find regex` for a .NET regex. Diff hunks are matched the same way (context and `-` lines, with
line numbers ignored), so a diff made against one UTMT decompile still applies after other mods
have shifted lines. `--- /dev/null` creates a new entry. A patch whose text isn't found
is skipped with a `WARN` in `mods\modloader.gml.log`; everything else still loads.
Example: `mods_examples/CheatMenu`.

When the game reads a `data.win` that any enabled mod has loose assets for, the loader
runs UTMT's own library (`mods\tools\ImportLooseMod.csx`) on the vanilla file, applying
all mods in load order (a later mod wins on the same name). Sprites and sounds are imported
before code, so GML can reference new asset names. The patched data goes to the game
from memory. The `data.win` on disk is never modified.

**When a mod is broken**, the others still load. A mod with a full `.gml` that doesn't compile is
left out as a whole for that `data.win`, because the rest of it may call the missing code. A sprite
with an unreadable or oversized PNG, and a patch that doesn't apply, are skipped on their own. If
nothing usable is left, or on any other error, the game runs vanilla. `mods\modloader.gml.log`
names each skipped mod and file (search for `ERROR` and `WARN`).

**Compile cache.** The compiler's output is kept in `mods\cache\loosegml\<chapter>\` (`data.win`
plus `manifest.txt`) and served again on the next launch as long as nothing it depends on
changed: the content of every file under the mods' `code\`, `sprites\` and `sounds\`, which mod
folders take part and in what order, the vanilla `data.win` (size, mtime and content hash), the
compiler install and `LooseMods.dll`. Chapter 5 with CheatMenu, DialogueBacklog and
SpriteInspector: about 3–5 s of compiling becomes about 0.1 s. `modloader.log` says `cache HIT`, or
`cache MISS` with the first input that changed. A miss compiles as before and writes the cache in
the background (temp file + rename; the artifact's hash is checked on every hit, so a damaged
cache only costs one recompile). `gml_cache=0` in `modloader.ini`, or `DR_GML_CACHE=0` in the
environment, bypasses it; delete `mods\cache\` to clear it. Each chapter's entry is about the
size of its `data.win`.

- Sprite PNGs are packed onto new texture pages. A replaced frame 0 with a different size
  resizes the sprite. Precise collision masks are regenerated only for sprites that
  already had one.
- Sounds are embedded in `data.win` (default audio group) and play through the normal
  `snd_play`. This also works for *streamed* sounds (see below).

### Streamed music and sounds

DELTARUNE streams audio from two places, and each has its own override:

| Original | Override with | How |
|---|---|---|
| `mus\<file>.ogg` (the music; no sound entry in `data.win`, played with `audio_create_stream`) | `mods\<Mod>\mus\<file>.ogg` (same file name) | At run time: LooseMods swaps the path the game passes to `audio_create_stream` for the mod's file |
| `chapterN_windows\<name>.ogg` next to `data.win` (a streamed sound entry: `SOND` flags without `IsEmbedded`/`IsCompressed`, the file name in its `File` field) | `mods\<Mod>\chapterN_windows\sounds\<name>.ogg` (the **sound name**, like any other sound) | At load time: the replacement is embedded into the patched `data.win` and the entry becomes an embedded Ogg |

- Nothing in the game folder is written or copied: `mus\` and the `.ogg` files next to
  `data.win` stay untouched, and removing the mod (or prefixing it with `_`) restores the
  original on the next launch. With no `mus\` overrides installed the hook isn't installed.
- A later mod in the load order wins. A conflict is logged with the winner:
  `stream override conflict: mus\legend_altered.ogg provided by ModA, ModB; ModB wins (load order)`
  (`[DR] sound <name>: provided by ModA, ModB; ModB wins (load order)` for `sounds\`).
- Every applied override is logged with its mod and file (`stream override: mus\x.ogg <- <path>
  (mod M)` at start, then `STREAM OVERRIDE "..." => "..." (mod M)` each time the track is opened;
  `[DR] sound <name> (M): streamed sound (was <name>.ogg next to data.win ...) <- <path>` in
  `modloader.gml.log`).
- Bad files are skipped with a `WARN` naming the mod and file, never a crash: a `mus\` file the
  game doesn't have, a file that isn't Ogg data or can't be read, and a sound name that doesn't
  exist (*"did you mean …?"*; it would become an unused new sound).
- **Original external file names are not a target.** An `.ogg` dropped next to a mod's
  `data.win` path (`mods\<Mod>\chapterN_windows\<name>.ogg`, or the mod root / `all_chapters\`)
  does nothing, because the runner opens those itself; the loader warns and names the
  `sounds\<name>.ogg` path to use instead. Use the sound name (find it with UTMT, or the file
  name without `.ogg`, which is the same for every streamed sound in DELTARUNE).

Needs `mods\tools\utmt\` (UndertaleModTool CLI 0.9.2.0, `UTMT_CLI_*-Windows.zip`) and
`mods\tools\ImportLooseMod.csx` (from `tools/`; `ImportGMLFolder.csx` is the older
code-only version and is used if `ImportLooseMod.csx` is absent). You can override the CLI
path with `utmt_cli=` in `modloader.ini` and the timeout with `gml_timeout_ms=` (default 300000).
Ch2 with 216 GML files plus a few assets takes about 6 s.

**Shrinking a loose-GML mod into patches:** `python tools/gml_to_patches.py <game> <src_mod> <out_mod>`
decompiles vanilla for every `.gml` the mod replaces and writes a `.diff` wherever that's
smaller (new or heavily rewritten entries stay as full `.gml`). For Local Multiplayer v19 this
gives 25 MB → 4 MB, 1759 of 2812 entries as diffs, and a build identical to the full mod
(all 2812 entries decompile the same). Because patches only touch the changed lines, other
mods (e.g. CheatMenu's `obj_time_Step_1` append) stack on the same scripts.

**Converting an xdelta mod:** `python tools/xdelta_to_gml.py <game> <ModName>
chapter2_windows=patch.xdelta ...` keeps only the code entries the patch changed and
warns about asset differences (export those with UTMT into `sprites\`/`sounds\`).

### Checking that your code runs (`log_scripts`)

Set `log_scripts=2` in `mods\modloader.ini` and `mods\modloader.log` gets one line the first
time each piece of your mod's code runs, tagged with the mod that provides it:

```
[loosemods] code first run: gml_Object_obj_ui_version_Draw_0 [mod: LogTest]
[loosemods] script first run: gml_Script_lstest_hello [mod: LogTest]
```

- `code` lines are object events and `gml_GlobalScript_*` bodies (YYToolkit's `Code_Execute`
  hook). `script` lines are function calls, including script-to-script calls (`gm::Observe("")`
  in `yyc_interop/include/script_hooks.hpp`; VM runners such as DELTARUNE only).
- Attribution comes from your `code\` file names (`gml_GlobalScript_X` also covers
  `gml_Script_X`) and from every `function name(` line in your `.gml` files. Names that more
  than one mod touches show as `[mod: A+B]`. There is no line number: the hooks see calls, not
  source lines.
- `log_scripts=1` logs every first run, vanilla included (untagged); `0` (default) installs no
  hooks at all.
- Only the first run is logged; the code that runs before YYToolkit is up (global script bodies
  at startup) is not seen. To print values, use `show_debug_message` as usual: its output goes
  to the game's own debug output, not to `modloader.log`.

## Bootstrap proxy and Aurie

The proxy boots the [Aurie](https://github.com/AurieFramework/Aurie) +
[YYToolkit](https://github.com/AurieFramework/YYToolkit) stack. AuriePatcher is not needed and
`DELTARUNE.exe` stays unmodified:

```
mods\native\AurieCore.dll      Aurie v2.0.2 (loaded by the proxy; Aurie loads any other mods\native\*.dll)
mods\aurie\YYToolkit.dll       YYToolkit v5 (fork, external/YYToolkit)
mods\aurie\LooseMods.dll       loose mods (loosemods/)
mods\aurie\ModHost.dll         plugin host (modhost/)
mods\aurie\DeltaruneYYTK.dll   example plugin (yytk_plugin/)
```

**Startup sequence:**
1. The proxy detours the exe's entry point and parks the main thread before any game code
   runs. This is the same state AuriePatcher's trampoline produces.
2. It loads AurieCore (`bootstrap=`).
3. AurieCore runs the early init of the modules in `mods\aurie`:
   - YYToolkit's runner hooks;
   - LooseMods' `ReadEntireFile` hook, which must exist before the first `data.win` read.
4. AurieCore resumes the game. If nothing resumes it within `aurie_timeout_ms` (30 s), the
   proxy resumes it itself.

**What stays in the proxy, because it must be in place before AurieCore runs or fixes
AurieCore itself:**

- **Wine early-launch detection.** AurieCore checks for early launch with
  `NtQueryInformationThread(ThreadSystemThreadInformation)`, which Wine does not implement.
  The proxy answers it for the parked main thread.
- **Working directory restore.** AurieCore does `SetCurrentDirectoryW(<exe folder>)`. The
  launcher starts each chapter as `DELTARUNE.exe -game data.win` with the working directory
  `chapterN_windows\`, so after the chdir the relative `data.win` resolves to the launcher's
  and Play loops back to chapter select. The proxy restores the start directory before the
  game's entry point continues.
- **Hidden console.** It hides the console window AurieCore opens in every process
  (`aurie_console=1` keeps it).

Without AurieCore the proxy loads nothing and the game runs vanilla. Loose mods need the
Aurie stack.

### YYToolkit patch (DELTARUNE runner)

The stock `YYToolkit.dll` v5.0.0c fails init on this game with `Failed to locate room
data!` and gets purged. Its `Zeus::VM::FindRoomData` expects the room lookup to be
inlined in `F_RoomInstanceClear`. In DELTARUNE's runner that function calls a separate
`Room_Data(index)` (`0x1400B6330`, room array `0x1405FC130`).
`third_party/yytk_patch/0001-vm-room-data-non-inlined.patch` (base commit in
`BASE_COMMIT.txt`, the `experimental` branch) teaches Zeus to follow that call. The
built DLL is `third_party/aurie_bin/YYToolkit-5.0.0-deltarune.dll`, which installs as
`mods\aurie\YYToolkit.dll`.

Rebuild: clone YYToolkit `experimental` at the base commit, `git apply` the patch, then
`MSBuild YYToolkit\YYToolkit.vcxproj -p:Configuration=Release -p:Platform=x64`.

### Known YYToolkit 5.0.0 limitations here

* `EVENT_FRAME` / `EVENT_RESIZE` never fire in stock YYTK 5.0.0. It has no code path that
  installs its Stage 3 D3D11 `Present` hook. The fork this repo pins (`external/YYToolkit`,
  upstream PR #89) fixes this; frame callbacks were verified on DELTARUNE on 2026-11-08. With
  a stock build, drive per-frame work from `EVENT_OBJECT_CALL` instead (the example plugin
  keys off `gml_Object_obj_gamecontroller_Step_1`).
* `GetInstanceMember(<global CInstance>, name)` crashes in the runner's `YYGetString`
  (`0x1401BF58C`). Read globals with `CallBuiltin("variable_global_get", {name})`.
* Aurie normally opens a console window ("Aurie Framework Log") in every chapter
  process. The proxy suppresses it (`AllocConsole` hook); set `aurie_console=1` in
  `modloader.ini` to get it back. Logs still go to `aurie.log` in the game folder.

### Example plugin: `yytk_plugin/`

`build.bat` builds `DeltaruneYYTK.dll`, which goes in `mods\aurie\`. It logs the first
GML events, then about once a second logs the room, `global.chapter`, `global.gold`, and
a running count of GML events. Its headers are YYTK's v5 `Shared/` headers
(`include/YYTK_SOURCE_COMMIT.txt`). The old `mod_test/aurie_build` plugins used v4.0.1 headers, which don't match the
v5 DLL (v5 "breaks all v4 mods"); they were deleted.

### Plugins: ModHost and name-based script hooks

* `modhost/` - **ModHost** goes in `mods\aurie\`. It loads plugins from
  `mods\plugins\<folder>\`, each described by a `plugin.ini`, in dependency order. It skips
  plugins made for the other runner type (VM/YYC) or for another game, and logs every decision
  to `mods\modhost.log`. See `modhost/README.md`.
* `yyc_interop/include/script_hooks.hpp` - hook GML scripts by name from a C++ plugin: run
  code before a call (`gm::Observe`), replace the body natively (`gm::Replace`), see or change
  the result (`gm::AddPostHook`), or redirect a call (`gm::Redirect`). One API covers both
  runner types; several plugins share one hook set. Call order and the rules for several mods
  on one script: `yyc_interop/README.md`, "Using pre-hooks, replacements and post-hooks
  together".
* `include/gml_runtime.hpp` - compile and run GML source in the live game (VM and YYC) through
  one runtime per process that every plugin shares: one CLR, one link cache (see
  `gml_runtime/README.md`).

## Mod storage

A mod's settings and saved files go in two central folders, not in the mod's own folder. This
works the way BepInEx does it, so updating or deleting a mod never wipes what it saved:

```
<game>\mods\config\<ModId>.ini        settings          (BepInEx: BepInEx\config\<GUID>.cfg)
<game>\mods\data\<ModId>\             anything else     (no BepInEx equivalent; mods made their own)
<game>\mods\data\<ModId>\logs\        logs, transcripts
```

- **config\\** holds one small INI per mod: what a user might edit, or copy to another install.
- **data\\** holds whatever a mod produces: caches, transcripts, exported files, logs.

ModHost (`mods\aurie\ModHost.dll`) provides both folders, on VM games (DELTARUNE) and YYC games
alike. It adds three GML functions, which any loose GML or runtime-GML mod can call:

| Function | Returns |
|---|---|
| `modloader_config_path(mod_id)` | `"<game>\mods\config\<mod_id>.ini"` |
| `modloader_data_dir(mod_id)` | `"<game>\mods\data\<mod_id>\"` |
| `modloader_log_dir(mod_id)` | `"<game>\mods\data\<mod_id>\logs\"` |

Each function creates the folders it names. It returns `""` when the id is invalid or when
ModHost could not open these folders to GML. Use the mod's folder name as `mod_id`; a valid id
is 1-64 characters of `[A-Za-z0-9._ -]` with no `..`, slash or drive letter.

GameMaker normally keeps GML file functions inside the save folder (`%LOCALAPPDATA%\<game>`,
which under Proton is inside the Wine prefix). ModHost lets the normal file functions through for
these two folders only: `file_text_*`, `ini_*`, `buffer_save`/`buffer_load`, `file_exists`,
`directory_create` and `file_delete`. Every other path behaves as before.

```gml
var _cfg = modloader_config_path("MyMod");
if (_cfg == "") _cfg = "mymod.ini";                   // no ModHost: save folder, as before
ini_open(_cfg);
var _lines = ini_read_real("ui", "lines", 40);
ini_close();

var _f = file_text_open_append(modloader_log_dir("MyMod") + "transcript.txt");
file_text_write_string(_f, "hello"); file_text_writeln(_f);
file_text_close(_f);
```

If a mod's code calls these functions in a VM game, ModHost must be installed. Without it, the
game stops at load with "Unable to find function". The release always includes ModHost, and the
compiler prints a warning when `mods\aurie\ModHost.dll` is missing. Native plugins get the same
folders through `PluginInfo::configPath` / `dataDir` (`modhost/README.md`). The design and the
runner details are in `docs/mod_storage.md`.

A mod that should also run on an older loader can put the calls inside `try`/`catch` and treat a
throw like `""`. An older compiler doesn't know these names and compiles them as variable calls,
which throw at run time. `mods_examples/DialogueBacklog` (`scr_drbacklog_storage`) does this. It
also moves the files it kept in the save folder over, once.

## Safety

The proxy contains no game addresses. LooseMods has none either: at start-up it finds
`ReadEntireFile`, the runner allocator, `FileExists` and the CCode list from byte signatures and
string anchors (`modloader/include/runner_file_io.hpp`; evidence in `RE/11_file_io.md`). The same
code resolves DELTARUNE (VM) and Dwarf Eats Mountain (YYC). A part is on only if its target
resolves, and `mods\modloader.log` lists each one (`runner resolve: ...`, then `file overrides:
on`, `files added by mods: on`, `loose GML / sprites / sounds: on`, `event redirects: on`, or
`OFF (<reason>)`). If a game update breaks a signature, that part stays off and the game runs
without it.

Script redirects find their hook point by name at run time and are not pinned.

## Addresses

LooseMods resolves these at run time (`runner_file_io.hpp`). The DELTARUNE values are listed so
they can be matched against the IDB:

| What | DELTARUNE RVA | Doc |
|---|---|---|
| `ReadEntireFile(const char* utf8, unsigned* size)` | `0x92C40` | RE/09, RE/11 |
| Runner allocator used by `ReadEntireFile` | `0x38F430` | RE/09, RE/11 |
| `FileExists(absolute path)`, behind exists-in-bundle / exists-in-sandbox | `0x920D0` | RE/11 |
| CCode list head (`CCode::m_Next` @ +8, `m_Name` @ +128) | `0x8C9EC8` | RE/10, RE/11 |
