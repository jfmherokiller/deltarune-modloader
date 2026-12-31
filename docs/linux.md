# Linux (Steam + Proton)

Everything runs on Linux: the game and loader under Proton, the build, the mod tools, and the
Runner Studio editor natively.

## Play with mods

1. Install the release zip into the game folder as on Windows.
2. Make Proton load the proxy DLL, once:
   `python3 tools/proton_setup.py` (close the game first; `--check` / `--remove` to inspect or undo),
   or set the launch option `WINEDLLOVERRIDES="version=n,b" %command%`.
3. Loose GML / sprite / sound mods work with the **Windows** UTMT CLI in `mods/tools/utmt/`
   (the loader starts it inside Proton).

Under Wine:
- the bootstrap proxy (`version.dll`) answers `NtQueryInformationThread(ThreadSystemThreadInformation)`
  for the parked main thread. Wine does not implement that class, so AurieCore could not tell it
  was in early launch, mapped YYToolkit late, and YYToolkit crashed. Logged as
  `hook NtQueryInformationThread (Wine: Aurie early-launch detection)` in `mods/modloader.log`;
- LooseMods (`mods/aurie/LooseMods.dll`) rewrites the chapter relaunch command line to an absolute
  `data.win` path.

To run DELTARUNE under Proton without the Steam client (no cloud-sync prompt after a killed
run), call the Proton script directly:

```sh
STEAM_COMPAT_DATA_PATH=<library>/steamapps/compatdata/1671210 \
STEAM_COMPAT_CLIENT_INSTALL_PATH=~/.local/share/Steam SteamAppId=1671210 \
WINEDLLOVERRIDES="version=n,b" <proton dir>/proton run <game dir>/DELTARUNE.exe
```

### Stay on the latest release automatically

`scripts/update_game_install.py` installs the newest GitHub release (every push to main makes
one) into the game folder: `version.dll`, `mods/native`, `mods/aurie` (plus Runner Studio's
`RunnerEditor.dll`), `mods/tools` and `mods/plugins`. It never overwrites `mods/modloader.ini`
or `load_order.txt`, never touches mod folders, does nothing while `DELTARUNE.exe` or the
compiler runs, and copies every file it replaces to `<backup dir>/<date>-autoupdate-<tag>/`.
The installed tag is kept in `mods/.modloader-release`.

```sh
scripts/update_game_install.py --dry-run          # what would change
scripts/update_game_install.py                    # update now
scripts/update_game_install.py --install-timer --backup-dir <dir>   # systemd --user, every 10 min
journalctl --user -u deltarune-autoupdate         # what it did
scripts/update_game_install.py --remove-timer
```

Settings (`DR_GAME_DIR`, `DR_BACKUP_DIR`) live in `~/.config/deltarune-modloader/autoupdate.conf`.

## Build (clang-cl, MSVC ABI)

Needs `clang`, `lld`, and an MSVC + Windows SDK sysroot:

```sh
# from a mounted Windows install (symlinks, nothing copied)
python3 tools/msvc_sysroot.py --windows-root /mnt/c --output ~/.cache/msvc-sysroot
# or download it (accepts Microsoft's license): xwin --accept-license splat --output ~/.xwin

modloader/build.sh                 # version.dll
modloader/yytk_plugin/build.sh     # DeltaruneYYTK.dll
modloader/yytk_probe/build.sh      # YYTKProbe.dll
tools/build_yytoolkit.sh out/yytk  # YYToolkit.dll from the submodule
editor/runtime/build.sh [test]     # RunnerEditor.dll; `test` runs the native tests under wine
modloader/yyc_runtime_dump/build.sh  # YYCRuntimeDump.dll  (YYC toolchain, docs/yyc_il2cpp.md)
modloader/yyc_interop/build.sh       # YYCHookDemo.dll, example mod for yyc_interop.hpp
modloader/yyc_vm_probe/build.sh      # YYCVmProbe.dll, bytecode-on-YYC experiment
```

`MSVC_SYSROOT` overrides the sysroot location. Exports and imports match the MSVC builds.

## CI

`.github/workflows/linux-ci.yml` runs on every push and pull request to `main` (ubuntu-latest). For
pushes that make a release, `release.yml` runs it first and publishes only when it passes.
It calls `tools/ci_linux.sh`, which runs the same stages locally:

```sh
tools/ci_linux.sh                 # all stages
tools/ci_linux.sh compiler-tests  # loose-mod compiler build + compiler/tests (.NET 10 SDK)
tools/ci_linux.sh plugins         # version.dll, YYToolkit and every plugin, clang-cl
tools/ci_linux.sh plugin-tests    # modhost unit tests (native) + DLL load/export tests under wine
tools/ci_linux.sh editor-native   # editor/runtime native test executables under wine
tools/ci_linux.sh editor-node     # editor Node tests against the wine-hosted fixtures
tools/ci_linux.sh editor-app      # npm ci, package Runner Studio for Linux, headless launch smoke
```

Needs `clang`, `lld`, `llvm`, `wine`, `node`, the .NET 10 SDK, both submodules (recursive) and an MSVC sysroot (see
above); CI downloads the sysroot with xwin and caches it. The plugins are Windows-only, so they
are cross-compiled and load-tested under wine by `tools/ci/dll_smoke.c`, which loads each DLL and
checks its exports. Any failure, or any skipped Node test other than the Windows-only pipe
discovery test, fails the job.

## Mod tools

- `mods/tools/export_sprites.sh <chapter> <Mod> <sprite...>`: Linux version of `export_sprites.bat`.
- `xdelta_to_gml.py`, `gml_to_patches.py` find the CLI through `utmt_cli.py`, in this order:
  `$UTMT_CLI` (an `.exe` runs through wine), a native `utmtcli` / `UndertaleModCli` on PATH, or
  `mods/tools/utmt/UndertaleModCli.exe` through `$WINE`. The native Linux CLI is much faster.

## Runner Studio editor

`cd editor && npm ci && npm start`. If `node_modules` was installed on Windows (shared drive), the
matching Linux Electron is downloaded once into `editor/.electron-linux-x64/` (pinned version,
checksum-verified); `RUNNER_STUDIO_ELECTRON` overrides it.

Native Linux processes cannot open Wine named pipes, so under Wine `RunnerEditor.dll` also listens
on `127.0.0.1` behind a random 256-bit token and writes
`~/.cache/runner-studio/RunnerEditor-<pid>.json` (`$XDG_CACHE_HOME` and
`$RUNNER_STUDIO_RUNTIME_DIR` are honoured; `XDG_RUNTIME_DIR` is not, because Steam's container gives
the game a private one). The relay only forwards to the existing read-only pipes; the Cheat Engine
pipe is not exposed. `RUNNER_EDITOR_RELAY=0` disables it. Entries record the Unix pid and start
time, because wineserver keeps an exited game's listening socket open; the editor prunes entries
whose process is gone.
