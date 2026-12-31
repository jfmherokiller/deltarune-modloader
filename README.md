# DELTARUNE Mod Loader (Chapters 1–5) — mods, cheat menu and modding tools

A free, open-source **mod loader for DELTARUNE** on Steam (Chapters 1–5, Windows and Linux/Proton).
Install mods by dropping loose files into a `mods` folder: replaced **GML scripts, sprites, sounds
and music** load at startup, with **no xdelta patches** and no changes to the game's `data.win` or
`.exe`. It ships an in-game **cheat menu** (money incl. Chapter 5 Flowery/Pink Dollars, stats,
items, instant battle win, flag editor), a dialogue backlog, a sprite inspector, a plugin host and
a live inspector/editor. The same framework (Aurie + YYToolkit) also works on other **GameMaker**
games, including YYC (native-compiled) ones.

**Keywords:** DELTARUNE mods, DELTARUNE modding, how to install DELTARUNE mods, DELTARUNE cheats,
DELTARUNE Chapter 5 mod, GameMaker mod loader, GML mods, UndertaleModTool alternative to xdelta,
Aurie, YYToolkit, BepInEx-style plugin loader for GameMaker.

## Features

- **Loose-file mods:** override any game file; replace or patch GML code, sprites, sounds and streamed
  music per chapter. Several mods stack, with a load order. Compiled results are cached, so later
  launches are fast.
- **No game edits:** `version.dll` is a thin bootstrap (like BepInEx's Doorstop). Delete it to uninstall.
- **Example mods:** [CheatMenu](mods_examples/CheatMenu) (F7), [DialogueBacklog](mods_examples/DialogueBacklog)
  (T), [SpriteInspector](mods_examples/SpriteInspector) (F9).
- **For mod authors:** native plugins through ModHost, script hooks by name (VM and YYC), running GML
  compiled at run time, and the Runner Studio editor with a live runtime inspector.
- **Linux / Proton:** the loader, tools and editor run on Linux; see [`docs/linux.md`](docs/linux.md).

## What's in the repo

| Folder | What |
|---|---|
| [`mods_examples/`](mods_examples/) | Example mods: `CheatMenu` (F7 in-game cheat overlay; new object/sprite/sound + patch files), `SpriteInspector` (F9 labels every sprite on screen with its name), `DialogueBacklog` (T key: Ace Attorney-style history of every dialogue line, saved per chapter) |
| [`modloader/`](modloader/README.md) | `version.dll` proxy mod loader. It handles loose-file overrides, **loose `.gml` script replacement** (no xdelta, and `data.win` is never modified), script redirects, and loads Aurie + YYToolkit (patched for DELTARUNE). |
| [`modloader/yytk_plugin/`](modloader/yytk_plugin) | Example YYToolkit v5 plugin that reads the room and globals live. |
| [`modloader/yytk_probe/`](modloader/yytk_probe) | `YYTKProbe.dll`: game-independent self-test of the YYToolkit APIs an editor needs (PASS/FAIL to `yytk_probe.log`). |
| [`modloader/tools/`](modloader/tools) | `ImportLooseMod.csx` (loose GML/patch/sprite/sound import), `export_sprites.bat` (copy original sprite frames into a mod), `xdelta_to_gml.py` (xdelta mod → loose GML) and `gml_to_patches.py` (full `.gml` → `.diff` patches). |
| [`external/YYToolkit`](https://github.com/jfmherokiller/YYToolkit/tree/deltarune) | Submodule: our YYToolkit fork (branch `deltarune`) = upstream `experimental` plus [#85](https://github.com/AurieFramework/YYToolkit/pull/85) (Room_Data on VM runners), [#83](https://github.com/AurieFramework/YYToolkit/pull/83) (EVENT_FRAME never fired) and [#86](https://github.com/AurieFramework/YYToolkit/pull/86) (GetInstanceMember crash on built-ins). |
| [`RE/`](RE/00_README.md) | Reverse-engineering notes for `DELTARUNE.exe` (VM, `data.win` loader, instances, globals) and the Cheat Engine / PINCE stat trainers. |

## Example: CheatMenu

[`mods_examples/CheatMenu`](mods_examples/CheatMenu) puts the Cheat Engine table inside the game.
Press **F7** anywhere to freeze the game and open it. It's built only from loose files: a new object,
sprite and sound, plus two small patches, so it stacks with other mods.

<img src="docs/images/cheatmenu.png" alt="CheatMenu overlay: Gold, Heal party, Fill TP, Lock HP, No damage, Infinite TP, per-character AT/DF/MAG/Max HP" width="480">

## Example: SpriteInspector

[`mods_examples/SpriteInspector`](mods_examples/SpriteInspector) is a tool for sprite modders. Press **F9** to
label every sprite on screen with its name and frame, with a list of the room's sprites at the top left.
**Shift+F9** copies the list. Get the original frames with `mods\tools\export_sprites.bat`, edit them,
and drop them into your mod (see [Replacing a sprite](modloader/README.md#replacing-a-sprite-step-by-step)).

<img src="docs/images/spriteinspector.png" alt="SpriteInspector: sprite names labeled over every object in room_dw_city_mice, with a sprite list panel" width="640">

## Install (players)

1. Download the [latest release](https://github.com/jfmherokiller/deltarune-modloader/releases/latest) zip and extract it into the DELTARUNE folder, next to `DELTARUNE.exe`.
2. Put each mod in `mods\<ModName>\`. The bundled example mods are named `_CheatMenu` etc.; remove the
   leading `_` to turn one on. See [`modloader/README.md`](modloader/README.md) for the layout.
3. Loose GML is compiled by the bundled `mods\tools\compiler\LooseModCompiler.exe`. The
   [UndertaleModTool CLI](https://github.com/UnderminersTeam/UndertaleModTool/releases/tag/0.9.2.0) in
   `mods\tools\utmt\` is only a fallback.
4. Linux / Steam (Proton): set the launch options to `WINEDLLOVERRIDES="version=n,b" %command%`
   (details in [`docs/linux.md`](docs/linux.md)).

To uninstall, delete `version.dll`.

## Build

- **Loader:** `modloader\build.bat` (VS 2022, x64 Native Tools not required; it calls `vcvars64.bat`).
- **YYToolkit:** `git submodule update --init`, then
  `MSBuild external\YYToolkit\YYToolkit\YYToolkit.vcxproj -p:Configuration=Release -p:Platform=x64`.
- **Example plugin:** `modloader\yytk_plugin\build.bat`.
- **Release zip:** `python tools/package_release.py <version> <out.zip>` (see the script for inputs).
- **Linux:** `build.sh` next to each `build.bat` (clang-cl + lld) and `tools/build_yytoolkit.sh`.
  Playing under Proton, the Linux mod tools and the editor: [`docs/linux.md`](docs/linux.md).

Every push to `main` that changes code runs [`.github/workflows/release.yml`](.github/workflows/release.yml).
It first runs the Linux CI (`linux-ci.yml`), and only when that passes
it builds all three from source on `windows-2022`, downloads AurieCore v2.0.2 (hash-checked), and
publishes a release with the next patch version (`v0.1.1`, `v0.1.2`, …). Pushes that only change
docs (`*.md`, `docs/`, `RE/`) don't make a release. You can also start it by hand from the Actions tab.

## Not included

- Game files, or decompiled game code (`RE/code/` stays local; you can regenerate it with UTMT).
- Third-party mods. Convert your own copy of an xdelta mod with `tools/xdelta_to_gml.py`.

## Licenses

The loader and docs are MIT ([LICENSE](LICENSE)). Vendored MinHook is BSD-2 (`modloader/third_party/minhook/LICENSE.txt`).
YYToolkit / Aurie are AGPL-3.0 and are used unmodified apart from the fork's patch; their headers are in `modloader/yytk_plugin/include`.
DELTARUNE is © Toby Fox. This project is not affiliated with Toby Fox.
