# 12 — Asset replacement and loose GML on YYC (Dwarf Eats Mountain) vs VM (DELTARUNE)

What it takes to replace sprites, textures, sounds and fonts, and to run loose GML, on a YYC
runner, compared with DELTARUNE's VM runner. Builds on `RE/11_file_io.md` (where the runner reads
files) and `docs/yyc_il2cpp.md` (the YYC toolchain).

Test target: Dwarf Eats Mountain (DEM) 1.1.0, GM runner 2024.14.4.268, YYC, data.win
SHA-256 `b1404d9a…154134`, Wine 11.23. Each claim is marked **verified** (run here),
**static** (read from binaries/sources) or **untested**.

## Result in one table

| Feature | VM (DELTARUNE) | YYC (DEM) |
|---|---|---|
| Sprites / texture pages at load time | data.win patch (LooseModCompiler), served through the `ReadEntireFile` hook | **the same**: the YYC data.win keeps `SPRT`/`TPAG`/`TXTR`; a LooseModCompiler-patched data.win loads and draws the new frames (verified) |
| Sprites at run time | GML `sprite_add` + `sprite_assign` / `sprite_replace` | the same; called from linked bytecode on YYC (verified) |
| Embedded sounds at load time | data.win patch (sound moved to the default group) | patch the **audio group file** (`<group>.dat`) instead; moving the sound out of its group stops the game at load (verified) |
| Streamed music | `audio_create_stream` path swap (LooseMods) | the same hook; `audio_create_stream` works on YYC (verified); path does not go through `ReadEntireFile` (RE/11) |
| Fonts | data.win `FONT` + `TPAG` patch | same chunks are in the YYC data.win (static); untested on either |
| New GML code | data.win `CODE` patch, or `gmlrt::Runtime` | only `gmlrt::Runtime` (`ExecuteCodeObject`); there is no `CODE` chunk to patch (verified earlier: `compiler/RUNTIME_COMPILER.md`) |
| Replace a script with loose GML | data.win `CODE` patch | needs a detour on the compiled script that runs linked bytecode (ROADMAP 42); `gm::Redirect` only targets compiled scripts today (static) |
| Replace / extend an object event | data.win `CODE` patch | YYTK `EVENT_OBJECT_CALL` (events go through `Code_Execute` on YYC) + linked bytecode (static; not built) |

So: **assets** need no YYC-specific code at all beyond the generic file hook, because the YYC
data.win is a normal asset container. Only **code** differs: VM games take a data.win patch, YYC
games take linked bytecode at run time.

## 1. The YYC data.win is an asset container (verified)

DEM's data.win chunks: `GEN8 OPTN LANG EXTN SOND AGRP SPRT BGND PATH SCPT GLOB SHDR FONT TMLN
OBJT FEDS ACRV SEQN TAGS ROOM UILR DAFL EMBI PSEM PSYS TPAG TGIN FEAT STRG TXTR AUDO`. No `CODE`,
`VARI` or `FUNC`. 527 sprites, 842 texture page items, 2 texture pages (stored as BZ2+QOI,
magic `2zoq`), 7 fonts, 37 sounds in 6 audio groups (all sounds live in `audio*.dat` group files,
not in data.win's `AUDO`).

- **UTMT round trip:** `compiler/build/linux-x64/LooseModCompiler load data.win` with an empty
  mod root and `DR_OUT_PIPE` set writes a data.win byte-identical to the original
  (1,587,634 bytes).
- **Asset patch:** a test mod with `sprites/sAdamantine_0.png` (16x16 magenta, original 14x14),
  `sprites/sModNew_0.png` (new 8x8 sprite) changed only `SPRT`, `TPAG` and `TXTR` (one new texture
  page). All other chunk sizes and the chunk order are unchanged.
- **In game** (patched data.win swapped in, probe below): `sprite_get_width(sAdamantine)` = 16, a
  pixel drawn from it is `16711935` (magenta); `sModNew` exists, is 8 wide and draws green
  (`65280`). The game ran normally.

Load-time asset mods therefore work on YYC through the same route as on DELTARUNE: serve a
patched data.win from the `ReadEntireFile` hook (resolved by signature on both exes, RE/11).
What LooseMods lacks on other games is that hook and the per-game check, not asset code.

## 2. Sounds: keep them in their group (verified)

`ImportLooseMod.csx` replaces an embedded sound by embedding the new data in data.win and moving
the `SOND` entry to the default group. On DEM this **stops the game at load**:

```
The GameMaker runtime has encountered an error!
An audio asset from the given audio group with the given index could not be found
 - gml_Script_anon@18007@gml_Object_oSys_Create_0:409   (native: audio_group_load)
```

`audio_group_load` walks the group file's entries and needs a `SOND` entry for every
(group, index). Moving `sndCoin` (group 2, index 7) out leaves index 7 without an owner. Not
checked on DELTARUNE (2023.6 data.win, mostly default-group sounds).

Working route, verified: rebuild the group file with the entry replaced and keep data.win as is.
`tools/audiogroup_dat.py replace audioSounds.dat out.dat 7=new.wav` (a no-op rebuild reproduces the
original byte for byte). With a 3 s tone in place of `sndCoin` (0.25 s), `audio_play_sound(sndCoin)`
played for 3000 ms in game. The group file is read through `ReadEntireFile` (RE/11, audio groups →
bundle wrapper), so a loader can serve it like data.win.

Second finding: from GM 2024.6, `SOND` stores `AudioLength` (UTMT `UndertaleSound.AudioLength`).
`audio_sound_length(sndCoin)` still returned `0.25` while the 3 s data played. Any replacement on a
2024.6+ data.win must update that field (ImportLooseMod does not set it).

Fix options for ImportLooseMod on YYC/2024 games, in order of preference:
1. replace the data inside the sound's own group file (`<group>.dat` / `audiogroupN.dat`), served by
   the file hook, and set `AudioLength` in data.win;
2. keep moving the sound to the default group, but add a hidden placeholder `SOND` entry that
   keeps the old (group, index) owned.

## 3. Assets at run time from a plugin (verified)

Called from GML linked at run time on DEM (`gmlrt::Runtime` through RunnerCompiler link mode):

| Call | Result |
|---|---|
| `sprite_add("modtest.png", 1, …)` (12x12, in the game folder) | new sprite, width 12 |
| `sprite_assign(sArkenstone, spr)` | `sArkenstone` 14 → 12 wide; drawing it gives the new pixels (`16711680`, blue) |
| `sprite_replace(sAmberuby, "modtest.png", 1, false, false, 0, 0)` | `sAmberuby` 16 → 12 wide |
| `audio_create_stream("modtest.ogg")` | a sound handle (`ref sound 300000`), length 1 s |
| `audio_play_sound(stream, 0, false)` | an instance id |

The same built-ins can be called without GML through YYTK `CallBuiltinEx`. This is the
recommended runtime route: the runner keeps texture pages, bounding boxes and collision masks
consistent itself.

**In-memory asset structures:** not pursued. The built-ins above do everything a mod or the
editor needs, and the `CSprite`/texture layout changes between runner versions. A raw-structure
route is only worth it for one thing GML cannot do: change an *embedded sound's* data under its
existing index. Proposed instead: a remap hook on the audio built-ins (`audio_play_sound*`,
`audio_sound_length`, …) that swaps the sound argument for the replacement's handle. That handles
the "new plays use the new sound" case, and instances already playing are left alone.

Things the runtime route changes or cannot do (for the live editor, card t_d740db12):
- `sprite_assign` takes size and origin from the source sprite; `sprite_add` takes the origin from
  its arguments. Keep the original origin: pass `sprite_get_xoffset/yoffset` of the original to
  `sprite_add`. Sprite size changes follow ROADMAP 37.
- **Revert:** `sprite_duplicate(original)` before the first assign, and `sprite_assign` the copy
  back later; `sprite_delete` the added sprites. Sounds: drop the remap, `audio_destroy_stream`.
- Not supported for Spine or vector sprites (the runner's own error strings say so).
- Paths are sandboxed: reads come from the game folder or the save folder (RE/11, ModHost's
  sandbox detour for `mods\`).

## 4. Fonts (static, untested)

Fonts are in data.win (`FONT` glyph tables plus `TPAG` items on the texture pages), so a data.win
patch covers them on both runners. DEM draws its text with Scribble, which builds on these font
assets (how it caches glyphs was not checked). At run time the exe has `font_add`, `font_add_sprite[_ext]` and
`font_replace_sprite[_ext]` strings; compiled code refers to fonts by index, so only a "replace"
style call (or a data.win patch) changes what existing code draws. Untested.

## 5. Loose GML (static + earlier verified runs)

- **VM:** keep compiling loose GML into data.win (LooseModCompiler). `gmlrt::Runtime` also works.
- **YYC:** the runner has no bytecode to replace, so loose GML runs through
  `ExecuteCodeObject` (`gmlrt::Runtime::CompileAndRun`, `modloader/include/gml_runtime.hpp`):
  verified on DEM (smoke test, 1000 runs; this probe called sprite/audio/surface built-ins from
  linked code with no faults).
  - **New code / snippets:** works today.
  - **Replacing a script:** `gm::Redirect` on YYC installs an inline detour from the script to
    another *compiled* script's function (`script_hooks.hpp`, `LocalRedirect`: `with->code`).
    For loose GML the detour target must be a native thunk that runs the linked code with the
    caller's self/other/arguments and writes the result back. Needs argument passing into linked
    code; this is ROADMAP 42.
  - **Object events:** go through `Code_Execute` on YYC, which YYToolkit hooks
    (`EVENT_OBJECT_CALL`). Appending or replacing an event = run linked code from that callback
    (and skip the original for a replace). Not built.
  - **data.win patching for code on YYC:** does not apply. YYC data.win has no `CODE`/`VARI`/`FUNC`,
    and compiled events/scripts are bound to native functions.

## Proposed follow-up tasks

1. ImportLooseMod: replace embedded sounds inside their own audio group (or keep a placeholder
   entry), set `SOND.AudioLength` on 2024.6+ data.win; the loader serves the patched `<group>.dat`
   through the `ReadEntireFile` hook. (S–M)
2. LooseMods on other games: resolve `ReadEntireFile` by signature (`tools/file_io_sigs.py`), gate
   by runner version string instead of the DELTARUNE check, enable sprite/sound/font loose assets on
   YYC games; keep `code/` off on YYC (ROADMAP 5). (M)
3. Loose GML on YYC: detour thunk running linked code for script replacement (ROADMAP 42), and
   event append/replace through `EVENT_OBJECT_CALL`. (M)
4. Audio remap hook for live sound replacement under existing indices (editor `liveAssets`). (S)

## Reproduce

1. `LooseModCompiler load <copy of data.win>` with `DR_MOD_DIRS=<mod root>` and
   `DR_OUT_PIPE=<empty file>`; strip the 8-byte length prefix for the patched data.win.
2. `tools/audiogroup_dat.py replace <game>/audioSounds.dat out.dat 7=tone.wav`.
3. Back up the install (`data.win`, `audioSounds.dat`, `version.dll`, `mods/`), copy the patched
   files in, install the current loader, fork YYToolkit (`tools/build_yytoolkit.sh`),
   `RunnerCompiler.dll` and the win-x64 compiler (`mods/tools/compiler`), and put the probe below with
   `link.txt` = `assets_probe.gml 1000000` into `mods/aurie/runnercompiler/`, plus `modtest.png`
   (12x12) and `modtest.ogg` (1 s) into the game folder.
4. Run under Wine with `WINEDLLOVERRIDES="version=n,b"`; the probe writes `ap_result.txt` to the
   prefix's `AppData/Local/<game>/`. Kill the wineserver and restore the backup.

Result line of the run: `adam_w=16 adam_px=16711935 new=1/8 new_px=65280 coin_len_meta=0.25 add=12
assign=14->12 assign_px=16711680 replace=16->12 stream=ref sound 300000 stream_len=1
coin_play_ms=3000`.

Probe, condensed (the run's copy also put `n=<event count>` first in the result). It runs once per
event and probes after ~1500 events, once the sound group is loaded:

```gml
global.ap_n = (variable_global_exists("ap_n") ? global.ap_n : 0) + 1;
if (variable_global_exists("ap_result")) return global.ap_result;
if (variable_global_exists("ap_inst"))
{
    if (audio_is_playing(global.ap_inst)) { global.ap_t1 = current_time; return "playing"; }
    var r = global.ap_s + " coin_play_ms=" + string(global.ap_t1 - global.ap_t0);
    global.ap_result = r;
    var f = file_text_open_write("ap_result.txt");
    file_text_write_string(f, r);
    file_text_close(f);
    return r;
}
if (global.ap_n < 1500 || !audio_group_is_loaded(audioSounds)) return "wait";
var s = "", surf = surface_create(32, 32);
surface_set_target(surf); draw_clear_alpha(c_black, 0); draw_sprite(sAdamantine, 0, 16, 16); surface_reset_target();
s += "adam_w=" + string(sprite_get_width(sAdamantine)) + " adam_px=" + string(surface_getpixel(surf, 16, 16));
var n = asset_get_index("sModNew");
surface_set_target(surf); draw_clear_alpha(c_black, 0); draw_sprite(n, 0, 0, 0); surface_reset_target();
s += " new=" + string(sprite_exists(n)) + "/" + string(sprite_get_width(n)) + " new_px=" + string(surface_getpixel(surf, 2, 2));
s += " coin_len_meta=" + string(audio_sound_length(sndCoin));
var spr = sprite_add("modtest.png", 1, false, false, 0, 0);
s += " add=" + string(sprite_get_width(spr));
var before = sprite_get_width(sArkenstone);
sprite_assign(sArkenstone, spr);
surface_set_target(surf); draw_clear_alpha(c_black, 0); draw_sprite(sArkenstone, 0, 0, 0); surface_reset_target();
s += " assign=" + string(before) + "->" + string(sprite_get_width(sArkenstone)) + " assign_px=" + string(surface_getpixel(surf, 2, 2));
var b2 = sprite_get_width(sAmberuby);
sprite_replace(sAmberuby, "modtest.png", 1, false, false, 0, 0);
s += " replace=" + string(b2) + "->" + string(sprite_get_width(sAmberuby));
var st = audio_create_stream("modtest.ogg");
s += " stream=" + string(st) + " stream_len=" + string(audio_sound_length(st));
surface_free(surf);
global.ap_s = s;
global.ap_inst = audio_play_sound(sndCoin, 0, false);
global.ap_t0 = current_time; global.ap_t1 = current_time;
return s;
```
