# ModHost

ModHost is the plugin host of this loader, in the role BepInEx's chainloader plays for Unity
games. It works on both kinds of GameMaker game:
- **VM** games run GML bytecode, e.g. DELTARUNE;
- **YYC** games run natively compiled GML, e.g. Dwarf Eats Mountain.

It is an Aurie module. It reads a manifest per plugin, decides which plugins load and in which
order, maps them with Aurie, and gives them a small interface (`include/modhost.hpp`):
- their own folder, config file and data folder (see "Mod storage" below);
- a shared log;
- the runner type.

```
<game>\
  version.dll                       loader (modloader/)
  mods\aurie\AurieCore.dll, YYToolkit.dll, ModHost.dll
  mods\plugins\
    HelloPlugin\plugin.ini, HelloPlugin.dll
    SomeOtherMod\plugin.ini, ...
  mods\config\example.hello.ini     HelloPlugin's settings (PluginInfo::configPath)
  mods\data\example.hello\          anything else it saves (PluginInfo::dataDir)
  mods\modhost.log                  what loaded, what was skipped and why, plugin log lines
```

## plugin.ini

```ini
[plugin]
id=example.hello              ; required; letters, digits, . _ -
name=Hello Plugin
version=1.0.0
dll=HelloPlugin.dll           ; required; relative to the plugin folder
runner=any                    ; any (default), vm or yyc
game=DELTARUNE.exe            ; optional; exe file name, case-insensitive
depends=other.id, lib.id>=1.2 ; optional
enabled=1                     ; 0 keeps the plugin installed but not loaded
```

### Load rules

`source/Manifest.cpp` applies these rules; `tests/resolve.cpp` tests them.

- A plugin is skipped when any of these holds:
  - its `plugin.ini` is invalid;
  - it is disabled;
  - its id duplicates a plugin earlier in id order;
  - its DLL is missing;
  - its `runner` or `game` does not match the running game.
- A plugin is also skipped when a dependency is missing, skipped, too old, or failed to map.
  Skips cascade to dependents.
- Dependencies load before their dependents. Otherwise plugins load in id order, so the order
  does not depend on folder names or file-system enumeration.
- Plugins in a dependency cycle are skipped.

Every decision is written to `mods\modhost.log`.

## Plugin side

A ModHost plugin is an ordinary Aurie/YYToolkit plugin. ModHost maps it with `MdMapImage`, so its
`ModulePreinitialize` and `ModuleInitialize` run as usual. `modhost.hpp` is optional:

```cpp
#include <modhost.hpp>
auto* host = modhost::Get();                          // nullptr without ModHost
const modhost::PluginInfo* me = host->GetPluginInfo(Module);
GetPrivateProfileStringW(L"hello", L"greeting", L"", buf, 256, me->configPath);
modhost::Log(Module, "%s %s on a %s runner", me->name, me->version,
             host->IsYYCRunner() ? "YYC" : "VM");
```

To hook scripts by name on either runner type, use `modloader/yyc_interop/include/script_hooks.hpp`.

## Mod storage (ModHost 1.1)

Settings and saved data live outside the plugin's folder, like BepInEx's `BepInEx\config\`. That
way, updating or deleting a plugin never wipes them (`docs/mod_storage.md`).

| API | Path | Created |
|---|---|---|
| `PluginInfo::configPath` | `mods\config\<id>.ini` | the folder at plugin load; the file by the plugin |
| `PluginInfo::dataDir` | `mods\data\<id>\` (trailing `\`) | at plugin load |
| `GetConfigPath(modId)`, `GetDataDir(modId)` | the same paths for any mod id, e.g. a GML mod's | the folder, on the call |

- `dataDir`, `GetConfigPath` and `GetDataDir` are new in 1.1. Check `modhost::HasStorage(host)`
  (`QueryVersion` 1.1 or later) before using them.
- ModHost 1.0 used `<plugin folder>\config.ini`. At plugin load, ModHost moves that file to
  `mods\config\<id>.ini` once and logs the move. If both files exist, the new one wins and the old
  one is ignored (also logged).
- A mod id is 1-64 characters of `[A-Za-z0-9._ -]`. It cannot start or end with a dot or space,
  and it cannot be a Windows device name. A plugin whose id breaks these rules keeps `config.ini`
  in its own folder and gets no `dataDir` (nullptr).
- GML mods get the same folders through `modloader_config_path`, `modloader_data_dir` and
  `modloader_log_dir`. ModHost registers these on both runner types (see "Mod storage" in
  `../README.md`).

The code is in three files:
- `source/Storage.cpp`: the rules and folder creation, tested by `tests/storage.cpp`;
- `source/GmlBuiltins.cpp`: the GML built-ins;
- `source/SandboxHook.cpp`: the save-path detour that lets GML reach these folders.

## Timing

ModHost loads plugins from its own `ModuleInitialize`. That runs after the game window exists and
YYToolkit has finished initializing, at the same point as plugins placed directly in
`mods\aurie`.

A plugin that must run before the game initializes still goes in `mods\aurie`. An example is
hooking something in the game's first frames. Aurie gives modules in `mods\aurie` an early-launch
`ModulePreinitialize`.

## Build

```
modloader/modhost/build.sh          # build/ModHost.dll, build/HelloPlugin.dll (clang-cl, see docs/linux.md)
modloader/modhost/build.sh test     # manifest/load-order and mod storage tests, host C++ compiler
modloader\modhost\build.bat         # Windows, MSVC
```

`example/plugin.ini` is the manifest for HelloPlugin.

## Verified (2026-11-08)

Both games ran the same test layout: HelloPlugin, ScriptHookDemo depending on it, plus plugins
restricted to VM, to YYC, to DELTARUNE, disabled, and with a missing dependency. Each was loaded
or skipped exactly as the rules say, and `GetPluginInfo`, the config path and `Log` worked from
the plugins.

| Game | Runner | Environment | Loaded | Skipped |
|---|---|---|---|---|
| DELTARUNE launcher | VM | Proton | 4 | 3 |
| Dwarf Eats Mountain 1.1.0 | YYC | Wine 11.21 | 3 | 4 |
