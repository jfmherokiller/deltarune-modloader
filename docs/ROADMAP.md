# Roadmap: a BepInEx-style mod framework for GameMaker (VM and YYC)

Goal: a single install that works in any GameMaker game:
- plugins and loose mods on both runner types, VM (bytecode) and YYC (native);
- name-based hooks, so mods survive game updates;
- the RunnerEditor pipe, so Runner Studio and other tools can attach to the running game.

This file is the task list. Evidence for the YYC parts is in `docs/yyc_il2cpp.md`.
Labels used below:
- **[bug]**, **[feature]**, **[test]** for the kind of task;
- size: **S** under a day, **M** a few days, **L** a week or more;
- **(upstream)** for work that belongs in YYToolkit/Aurie rather than this repo.

## Architecture (proposed)

| Layer | BepInEx equivalent | Lives in | State |
|---|---|---|---|
| `version.dll` bootstrap proxy | Doorstop | this repo, `modloader/src/bootstrap.c` | only parks the entry point and loads AurieCore, plus the fixes AurieCore needs (Wine early-launch, cwd, console) |
| LooseMods | (game-specific patchers) | this repo, `modloader/loosemods` | file overrides (also new files), loose GML, `redirects.txt`; runner hooks found at run time (`runner_file_io.hpp`), on VM and YYC |
| Aurie | (preloader) | upstream | works under Wine with our loader fix; see Aurie #23 |
| YYToolkit | runtime glue / Il2CppInterop core | fork `deltarune`, PRs upstream | runner detection, built-ins, `ExecuteCodeObject` (PR #91) |
| script registry + hooks by name | Harmony + interop | `modloader/yyc_interop` (`script_hooks.hpp`) | observe/redirect by name on VM and YYC, verified on both; full detours on YYC only |
| plugin host: config, logging, load order, dependencies | BepInEx chainloader | `modloader/modhost` (ModHost) | manifests, runner/game filters, dependencies, config path, shared log; verified on VM and YYC |
| tool bridge (pipe/TCP relay) | (UnityExplorer, debuggers) | `editor/runtime` (RunnerEditor) | read-only telemetry/inspector, opt-in automation channel (keys/wait/text/eval); verified telemetry on VM and YYC |
| loose GML at runtime | (ScriptEngine) | `compiler/` + `ExecuteCodeObject` | compiled snippets are linked and run on both runners (`gmlo_link.hpp`) through one shared runtime per process (`gml_runtime.hpp`, Aurie interface `GmlRuntime`); script replacement missing |

What belongs upstream: only generic, runner-agnostic primitives (execute code, runner type, script
lookup/hook API) are offered to YYToolkit as PRs. The plugin host and tool bridge stay here, the way
BepInEx sits on top of its runtime libraries.

## Done (2026-11-07)

- YYC symbol dump, runtime dump, interop header, bytecode-on-YYC probe (`docs/yyc_il2cpp.md`).
- YYToolkit:
  - `FWCodeEvent` argument order (PR #88);
  - frame/resize events (PR #89);
  - `ExecuteCodeObject` + `IsYYCRunner` (PR #91). All are on the fork's `deltarune` branch; #89 was
    already there.
- RunnerEditor reports `runnerType` (`vm`/`yyc`, from `code_is_compiled()`). The client validates it
  and the UI shows it. Verified live on Dwarf Eats Mountain (YYC) under Wine, the first live run of
  RunnerEditor on a YYC game: snapshot, globals, instances and instance fields all read.

## Done (2026-11-08)

- **VM script hooks** (`modloader/yyc_interop/include/vm_hooks.hpp`). Script-to-script calls on
  VM runners bypass `Code_Execute` and go through one routine, `VM_PushFrame`. The routine is
  found at run time by the trace string it alone references; one hook on it gives observers and
  redirects by name. Verified on the DELTARUNE launcher under Proton. RE notes:
  `RE/10_vm_and_scripts.md`.
- **One API for both runners** (`script_hooks.hpp`): `gm::Init`, `gm::Observe` and
  `gm::Redirect`. One DLL (`ScriptHookDemo`) ran on DELTARUNE (VM) and on Dwarf Eats Mountain
  (YYC).
- **ModHost** (`modloader/modhost`):
  - reads `mods/plugins/*/plugin.ini` (id, version, dll, runner, game, depends, enabled);
  - resolves the load order deterministically and logs every skip with its reason;
  - gives plugins their folder, config path, a shared log and the runner type;
  - the manifest rules have native unit tests.

  Verified on both games with a seven-plugin test layout.

## Done (2026-11-08, later)

- **Thin proxy.** `version.dll` was cut down to a Doorstop-style bootstrap of about 250 lines
  (`modloader/src/bootstrap.c`, was 794 lines). Every game-facing feature moved into the Aurie
  module LooseMods.
- **Less duplicated code:**
  - LooseMods hooks with Aurie's `MmCreateHook`, not a second MinHook copy.
  - Event redirects and `log_scripts` reuse YYToolkit's `Code_Execute` hook through
    `EVENT_OBJECT_CALL` instead of hooking it again.
  - Script redirects use the shared script-hook layer.
  - The proxy loads only AurieCore; AurieCore loads the rest of `mods\native` itself.
- **One script-hook set per process.** `script_hooks.hpp` publishes the hooks as the Aurie
  interface `GmScriptHooks`. Later plugins attach to it instead of hooking the same routine
  again; before this, two plugins' hooks saw each other's redirects in load order.
- **New bug found and fixed.** A `/MD` module that `fopen`s its log before the game's CRT sets up
  stdio receives the game's stdout. Shared fix: `modloader/include/append_log.hpp`.
- **Task 7 fixed.** On other games, LooseMods logs "does not match this exe ...: file overrides
  and loose GML are off" instead of "version check FAILED".

## Done (2026-11-14)

- **Runtime GML on VM and YYC (tasks 4 and 41).** One API, `gmlrt::CompileAndRun(source,
  self, result, err)` in `modloader/include/gml_runtime.hpp`, compiles GML in the game
  (`RuntimeExports.CompileObject`, the same Underanalyzer code as `GmlObjectCompiler`), links it
  against the live runner with the shared `gmlo::Linker` (`gmlo_link.hpp`; it detects YYC and
  lowers script calls there) and runs it through `Code_Execute`. Compile and link results are
  cached by source. Smoke test: `compiler/fixtures/runtime_gml/gmlrt_smoke.gml` (locals, loop,
  built-in calls, a global, an instance variable on the running instance, `room_speed`, a new
  string, `show_debug_message`) ran 1000 times through RunnerCompiler link mode on the DELTARUNE
  launcher (VM, Proton) and on Dwarf Eats Mountain (YYC, Wine 11). All 5 checks passed on both,
  with no fault and no growth per run against an empty-snippet control.
  `compiler/tests/test_gml_runtime.py` checks the committed objects, linked bytes and logs.
  Architecture and limits: `compiler/RUNTIME_COMPILER.md` "Runtime GML API". Follow-ups: tasks
  42–46.

## Done (2026-11-13)

- **CheatMenu Light World page (task 29).** F7 → **Light World...** edits `global.lhp`
  (1..`lmaxhp`, no overheal), `lmaxhp` (1..999), `lat` and `ldf` (0..999), `llv` (1..20) and `lxp`
  (0..99999). It lives in `scr_drcheat_page_lightworld`, and the side effects are in the page
  header and in RESEARCH.md: nothing levels up in the Light World, and `scr_become_light`
  recalculates `lhp` when Kris returns from the Dark World. Verified in Ch4 under Proton:
  - Light World (a temporary save with `darkzone` 0 in Toriel's house): the page showed the STAT
    screen's values (LV 1, HP 20/20, AT 10, DF 10, EXP 0). HP stopped at Max HP, and lowering Max
    HP to 10 took HP with it. After the edits, the game's STAT screen showed LV 5, HP 10/30, AT 12,
    DF 7, EXP 30 and NEXT 170.
  - Dark World save: the page opens and edits without errors and shows the HP note.
  - Ch1–5 compile with LooseModCompiler. The other chapters weren't run in-game.

- **CheatMenu Money page (task 27).** F7 → **Money...** replaces the Gold row. The rows come
  from the `drc_money` table (now in `scr_drcheat_page_money`): D$ (`global.gold`), Light World $
  (`global.lgold`), PT (`flag[1044]`, Ch3–4, 0..9999), Board points (`flag[1117]`, Ch3), F$
  (`flag[1411]`, Ch5) and P$ (`flag[1312]`, Ch5). Rows from other chapters are hidden. The page
  never writes the Ch5 F$ reveal state `flag[1412]`. Verified in-game under Proton, with a
  test-only harness that logged every `global.flag` change:
  - Ch3: PT and board points change by the table's steps. PT stops at 9999, board points at 0 and
    D$ at 99999. The TV Show page shows the same PT. The game's own completion save
    (`scr_complete_save_file`) wrote the edited PT into `filech3_3`, the file Ch4's
    `scr_load_chapter3` copies `global.flag` from.
  - Ch4: PT is shown and editable, and the board row is hidden.
  - Ch5: F$ and P$ edits show up at once in the dark-menu money box. A save with D$ 107598
    (above the cap) keeps its value on →, and ← lowers it normally. `flag[1412]` stayed 2.
  - Ch2: only D$ and Light World $ are shown, and both work.
  - The only flags that changed after each session were the edited currency flags. Nothing
    crashed and no GML errors appeared.
  - Not covered: spending PT at Gerson's table in Ch4, and the `flag[1412] == 1` note, which
    needs a save from before the F$ reveal.
- **RunnerCompiler live run (task 41, first half).** The spike plugin can now capture named code
  entries: `capture.txt` holds name prefixes, and the plugin walks the runner's CCode list on the
  first object event. Seven fixture snippets cover globals, instance variables, locals,
  built-ins, script calls, strings and arrays. They were compiled into the launcher data.win as a
  loose mod and captured live under Proton. The game did not crash. The pre-fixup and runtime
  pairs, word-by-word listings and logs are in `compiler/fixtures/runtime_bytecode/`. Only operand
  words of `pop`/`push`/`call`/`pushloc`/`pushglb`/`pushbltn` differ. Reproduce with
  `compiler/RUNTIME_COMPILER.md` ("Live run and fixtures").

## Done (2026-11-29)

- **CheatMenu Win battle (task 30).** F7 → **Enemies...** → **Win battle** runs each standing
  enemy's own SPARE event and then `scr_wincombat` as `obj_battlecontroller`. The game's win
  screen pays the pot and sets the same flags a natural spare-everyone win does. It works only on
  the player's turn. Scripted fights are refused with the reason in the footer: enemies in
  `scr_drcheat_nospare`, plus the per-chapter `scr_drcheat_nowin` list of fights with their own
  ending (they set `skipvictory` or call `scr_wincombat`). Both lists are generated by
  `tools/gen_nospare.csx`. Shadowguy and Guei stay allowed because only an optional ACT ending
  sets their `skipvictory`. Verified in Ch1–5 under Proton, one normal encounter per chapter. The
  Ch2 Sweet trio is refused. Not exercised: the tension bonus and multi-wave encounters, both of
  which the game's own win code handles. Details are in the CheatMenu README.
- **CheatMenu Flags page (task 31).** F7 → **Flags...** browses `global.plot` and
  `global.flag[n]`, bounded by `array_length(global.flag)`. It has All, Named and Non-zero
  filters and a jump-to-index key. Names come from our own `data/flags.json`, because the game's
  table is stripped. Flags that aren't in the list show *unknown* and can still be edited. Every
  write needs a Yes/No prompt with No preselected. The write is refused if the value changed
  after the prompt opened, and non-numeric values are read-only. Verified in Ch1–3 and Ch5 under
  Proton, with confirmed and cancelled edits checked against a flag-change log. The owner
  confirmed Ch4.
- **Both together (Ch2, Proton, one session).** The main page lists **Enemies...** and
  **Flags...** and both open from the overworld and in battle. On `flag[41]` a cancelled edit
  kept 71 and a confirmed edit wrote 72. Win battle against 3 Swatchlings then raised it to 75
  (+1 per enemy) and paid the 300 D$ pot, and the Flags page showed 75 in the next battle. The
  Sweet trio fight showed "Scripted fight: Sweet can't be spared" and went on. LooseModCompiler
  builds Ch1–5 cleanly (code OK (17), import OK).

## Done (2026-12-15)

- **LooseMods runner resolver (RE/11).** The fixed RVAs and 16-byte prologue checks are gone.
  `modloader/include/runner_file_io.hpp` finds `ReadEntireFile` from a rel32-free signature and
  the `LoadSave.cpp` anchor, which must agree. It takes the allocator from `ReadEntireFile`'s
  own call site, `FileExists` from the bundle and sandbox exists wrappers, and the CCode list
  head from the code-chunk loader. The CCode list is checked for `gml_*` names on first use. It
  is built on `image_scan.hpp`, the string-xref finder shared with `vm_hooks.hpp` and ModHost.
  `tools/file_io_sigs.py` reads the same signatures from the header. `FileExists` is hooked, so
  mods can add files the game does not ship. The log has one on/off line per part.
  Verified: on DELTARUNE under Proton, an override, an added file and loose GML all worked, and
  the second launch was a compile-cache hit. On Dwarf Eats Mountain under Wine, all parts
  resolved, and overrides of `options.ini` and `DEM_loc.json` showed in game.
- **Script hooks together (framework tasks 1–2).** Pre-hooks, native replacement and post-hooks
  were tested together on DELTARUNE Chapter 2 gameplay (Proton) with
  `modloader/yyc_interop/example/CombinedHooksDemo.cpp` and the `example/CombinedProbe` loose mod.
  - **Fix:** `vm::Find("name")` now looks up `gml_Script_name` before the bare name. In GM 2.3+
    the script file `i_ex.gml` adds a second CScript named `i_ex` (the file's top-level code), so
    hooks on real Chapter 2 scripts registered successfully but never fired. The launcher tests
    had not shown it because `get_version` and the `rp_probe` fixture have no same-named file
    (RE/10, "Implementation"). Redirecting an already redirected script now logs a warning
    (the last registration still wins, on VM and YYC alike).
  - **Verified, 2,700 frames with a save loaded, dialogue and one battle (encounter 56):**
    - pre + post on `stringsetloc`, `msgsetloc`, `scr_battle` and `scr_damage` (90 calls) paired
      6,284 calls with 0 mismatches;
    - `i_ex`, natively replaced, with an observer and a post-hook: 26,907 calls handled and
      2,929 declined to the body (instance refs). The post-hook saw the replacement's value in
      every case, with 0 order errors. 420 re-entrant calls from inside the replacement
      (`script_execute` → `VM::Exec`, declined) ran the GML body, and its result matched the
      C++ one in all 420;
    - recursive `rp_sum(10)` with an observed, replaced and post-hooked `rp_add` inside it:
      56,826 calls paired to depth 11, 0 wrong results, constant VM stack at the fixed call site;
    - no post-hook record pending at any frame boundary, 0 orphan stubs, 0 stale records;
    - performance: about 30 µs per frame in the demo's hooks. The average frame time over
      2,700 frames was 34.5 ms, and 34.6 ms with `hooks=0`.
  - The user also played Chapter 2 with the demo installed (saves, dialogue, battles, a game
    over) with no crash.
  - The install and the save folder were restored afterwards and diffed clean.

## Framework tasks

1. ~~**[feature] M: after-call hooks on VM.**~~ Done (2026-12-15). `VM_PushFrame` only sees the
   call start. Seeing the end needs the interpreter's `ret`/frame-pop path. With it, `gm::` could
   offer post-observers and result replacement on VM, as `yyc::Hook` already does on YYC.
   **RE done (2026-11-19):** see `RE/10_vm_and_scripts.md`, "Return / frame-pop path". Frames
   pop in the `ret`/`exit` opcode handlers (`g_VMOpHandlers[0x1C]`/`[0x1D]`, found through
   `DoCall`'s table entry) and in `VM_PopFrame` (exception unwinding). The normal loop is
   `0x1401D0550`; `0x1401D0160` runs only under the debugger. The recommended hook detours both
   handlers, reading the result at `*rax` after the original, plus a `VM_PopFrame` detour for
   dropped frames. Implementation: `gm::AddPostHook` / `gm::RemovePostHook` (interface 1.1)
   were committed together with task 2 (2026-12-15), because replacement builds on the same
   detours. Acceptance runs with `example/PostHookDemo.cpp` and the `example/ReplaceProbe`
   fixture on the DELTARUNE launcher (Proton, 900 frames each): `get_version` post-hook ran
   180,900 times, and replacing its result showed "PostHook v99" on screen with 0 caller
   mismatches; recursive `rp_sum(10)` → `rp_add` paired 18,900 calls to depth 11 with 0
   mismatches; pairall paired every script call (293k) with 0 pending/stale; a post-hook removed
   itself mid-call; `exit` returns gave `undefined`; `rp_throw` frames discarded by a caught
   exception (3,600) were dropped through `VM_PopFrame`, matching the unpaired calls exactly.
2. ~~**[feature] M: native replacement of VM scripts.**~~ Done (2026-12-15):
   `gm::Replace(name, fn, user)` / `gm::Unreplace` and the `std::function` form
   `gm::ReplaceWith` in `modloader/yyc_interop/include/script_hooks.hpp` (GmScriptHooks
   interface 1.2), VM and YYC.
   - **VM, bytecode callers:** the `VM_PushFrame` hook builds the frame as usual, then points
     the `VMExec` at a one-instruction `ret.v` stub. The `ret` detour (task 1's) runs the C++
     function with the frame's self/other/args, pushes its result and lets the original `ret`
     pop the frame, so the runner itself keeps the stack balanced. Method calls get their bound
     self.
   - **VM, native callers** (`script_execute` from a built-in or a plugin's `CallBuiltin`,
     built-ins calling methods): a detour on `VM::Exec` (`0x1401CFCF0`, the only function
     referencing `"script = %s\n"`) writes the result slot and skips the interpreter.
     YYToolkit's `CallGameScript` is YYC-only and does not reach VM scripts.
   - **YYC:** the existing entry-detour thunks.
   - **Rules:** observers always fire first and cannot cancel. A replacement handles a call
     (returns true with its result) or declines it (false). Several replacements of one script
     chain newest first; each decline passes the call to the next older one, then to the
     body. Registering on an already replaced script logs a warning to
     `mods/data/GmScriptHooks/logs/GmScriptHooks.log`. Post-hooks fire for replaced calls.
   - **Verified** on the DELTARUNE launcher under Proton with `example/ReplaceDemo.cpp` and the
     `example/ReplaceProbe` loose mod, over 900 frames:
     - about 250,000 replaced calls from bytecode and 20,000 from native code;
     - `get_version`, a recursive `rp_sum` through a replaced `rp_add`, and a bound struct
       method;
     - 9,000 declines to the body;
     - an unreplace / replace cycle;
     - 0 mismatches in GML;
     - constant VM stack use at every sampled call site (no drift), 0 orphan stub frames.

     On YYC (Dwarf Eats Mountain under Wine, 600 frames):
     - a replacement on `loc` that declines every call and a post-hook both ran 4,207 times;
     - a constant replacement of `getPriestCount` answered `script_execute` from C++.

     Not tested: the GML debugger loop. It dispatches `ret` through the same detour, so it
     should work.

   Tasks 1 and 2 together, on Chapter 2 gameplay: see "Done (2026-12-15)", "Script hooks
   together".
3. **[feature] S: ModHost follow-ups.**
   - plugins that must load in Aurie's early-launch phase (today they stay in `mods/aurie`);
   - `MdUnmapImage` on request, for the editor;
   - a per-plugin log file option;
   - listing loaded plugins over the RunnerEditor pipe.
4. ~~**[feature] L: runtime linking of compiled GML.**~~ Done (see Done 2026-11-14):
   `gmlrt` (`modloader/include/gml_runtime.hpp`) compiles, links and runs GML source on
   VM and YYC runners. Design, per-runner details and limits: `compiler/RUNTIME_COMPILER.md`
   ("Runtime GML API", "YYC: running linked bytecode", "VM: running linked bytecode").
   Follow-ups: 42–46.
5. **[feature] M: generic loose-asset overrides.** The runtime resolver part is done (see Done
   2026-12-15): `ReadEntireFile`, the allocator and `FileExists` are found by signature and
   string anchor, and file overrides work on Dwarf Eats Mountain (YYC). The plan for the rest,
   with the VM/YYC comparison and runner detection, is `docs/loose_files_other_games.md`. Still
   open, as tasks 49–55: the audio-group bug and `AudioLength` (49), skipping `code\` on YYC with
   a runner line in the log (50), and a sprite mod on DEM through LooseMods (51).
6. **[feature] S: version and feature checks.** Plugins built against new YYToolkit methods must
   not call them on an older YYToolkit. The fork part is done (task 25: 5.1 + `YYTKHasFeature`;
   suggest it upstream with #91). Still open: gate in `yyc_interop`.

## Loader / this repo

7. ~~**[bug] S: misleading log on other games.**~~ Fixed with the thin proxy (see Done).
8. ~~**[test] S: CI.**~~ Done (2026-11-28): `.github/workflows/linux-ci.yml` (ubuntu-latest, push
   and PRs to `main`) builds version.dll, YYToolkit and every plugin with clang-cl, runs the
   modhost unit tests natively, load-tests every DLL under wine, then runs the editor's native test
   executables under wine and the editor Node tests (84, 1 Windows-only skip) against them. Run
   46224642428 passed at 8e38edb. Script and setup: `tools/ci_linux.sh`, `docs/linux.md` "CI".
   The release build stays on Windows.
9. **[feature] S: a release flavour without the DELTARUNE parts.** Loader, Aurie, YYToolkit and
   RunnerEditor only, installable into any GameMaker game.
10. **[test] M: second YYC game, second runner version.** Every YYC result so far comes from one
    game. Include a live Tier B int32 write: Dwarf Eats Mountain has no int32 field (task 13).
11. **[bug] S: version checks in `yyc_vm_probe`.** It hard-codes `CCode` offsets from 2024.14;
    check the runner version before use, or derive the offsets from `Code_Execute`.
12. Replaced by the specific tasks 33–40 below (2026-11-08).

## Runner Studio editor

13. ~~**[feature] M: Tier B scalar writes**~~ **Done (2026-12-15):** a separate
   `RunnerMutate-<pid>` pipe and relay channel; the editor needs **Enable writes** per
   connection. Writes check a session nonce, room, target lifetime and expected value, then
   read back on the runner thread. Undo is conditional. Types are real, int32, int64, bool
   and string. Targets are globals, instance variables, and movement/drawing builtins through
   `SetBuiltin`; dynamic members use `variable_global_set`/`variable_instance_set`. VM and
   YYC have separate `ScalarBackend` classes. Synthetic tests pass, and live checks passed on
   VM (DELTARUNE; t_30fbe37e) and YYC (Dwarf Eats Mountain; t_a7e203cc). The per-backend
   checklists, exact results and restoration notes are in
   [`editor/LIVE_INSPECTOR_PLAN.md`](../editor/LIVE_INSPECTOR_PLAN.md#tier-b-verification);
   the VM fixture and drivers are in `editor/tests/live/`. The only coverage gap is an int32
   field on Dwarf Eats Mountain, which does not expose one; synthetic coverage remains in
   place.

   Follow-ups: the real combined Scripts + writes session passed (task 64, VM); the Wine
   registry identity and writes-enabled labels are fixed (task 65). The DEM int32 gap is
   tracked with the second YYC game (task 10).

14. ~~**[test] S: chapter-transition reconnection on DELTARUNE.**~~ **Done (2026-12-17,
    t_0613158a):** Runner Studio now follows the game across `game_change`. On a lost sample it
    shows *Reconnecting…*, keeps retrying the lost PID and adopts exactly one bridge that was not
    present at connect time; it gives up after 180 s. Live under Proton: 7 transitions (launcher ↔
    chapters 2, 3 and 5) plus one Return to Title (`game_restart`, same process, no drop). Every
    one reconnected without user action in 1.3–21 s, and the live global read (`global.chapter`)
    returned the new chapter's value each time. The operator also checked it by hand in all
    chapters. Two fixes came out of the run: the reconnect timer no longer waits on the lost
    process before it runs discovery, and Linux discovery stops listing exited chapter processes
    (their registry entries name wineserver, see below). Report: `docs/testing/ingame-test-session.md`.
    Follow-up: `TcpRelay.cpp` `UnixIdentity()` reads `/proc/self/stat` through Wine, which
    serves it from wineserver. Every entry therefore carries wineserver's PID and start time.
    The client treats that identity as unknown and probes the bridge (`answers()` in
    `editor/lib/runtime.cjs`). A DLL-side fix would need the real Unix PID of the game process.
15. ~~**[feature] M: a script panel.**~~ **Done (2026-12-17, t_e7413732):** Runner
    Studio's **Scripts** tab presents the shared `GmScriptHooks` snapshot: compiled scripts and
    events, runtime index/name, opt-in call count, and native address where supplied (YYC).
    It refreshes with the runtime snapshot and supports filtering plus name/call sorting; it has
    no VM/YYC-specific panel branch. Native and Electron synthetic tests cover the hook snapshot
    and UI. Live on VM: the panel showed 48 counted rows next to Tier B writes in one real
    Runner Studio connection on DELTARUNE Chapter 2 (task 64; record in
    [`editor/LIVE_INSPECTOR_PLAN.md`](../editor/LIVE_INSPECTOR_PLAN.md#combined-scripts--tier-b-session-roadmap-64)).
    Not yet live on YYC, and YYC counts are bounded to 64 scripts (`MaxYycCounted`); both are
    task 67.

16. ~~**[feature] L: live code.**~~ **Done (2026-12-19, t_fbc59e3f):** Runner Studio's **Apply
    live** compiles the active script or object-event buffer in the game (shared GmlRuntime, tasks
    46 and 44) and replaces the running code (task 42; declarations, task 43); **Revert live**
    restores it. `RunnerLive-<pid>` has its own nonce, explicit per-connection authorization,
    request-status reconciliation (never re-sent), release on disconnect, a five-second heartbeat
    lease and no re-apply on reconnect, and writes nothing to disk. `liveCode` is reported only
    when the in-game compiler is ready and the runner links code. Verified live through the UI on
    DELTARUNE (VM) and Dwarf Eats Mountain (YYC); rules and record in
    [`editor/LIVE_INSPECTOR_PLAN.md`](../editor/LIVE_INSPECTOR_PLAN.md#tier-e-live-gml-replacement-roadmap-16).
    Not covered: `.append`/`.prepend` fragments (no original source to combine with; live
    decompilation is t_2d58092d), constructors, top-level `#macro`/`enum`. `liveAssets` stays
    false: t_d740db12 (sprites/sounds).
17. **[feature] M: arrays/structs, watches, freezes** (inspector tiers C/D).
18. **[bug] S: unload safety.** The pipe workers are pinned until exit because YYToolkit's callback
    vector had no dispatch/removal synchronization (YYToolkit task 21). Task 21 is now fixed:
    removing callbacks is safe at any time. What is still missing is a wait for a callback
    invocation that is already running on the game thread when the plugin unloads. Keep
    "disconnect only" until that exists.
19. **[feature] L: GMEdit integration** (roadmap item 5 in `ARCHITECTURE.md`).

## YYToolkit / Aurie (upstream)

20. **[feature] S: review state.** PRs #85–#89 and #91, plus issue #90, are waiting for review.
    Upstream has not merged anything since February. Keep the fork `deltarune` branch as the
    integration branch.
21. ~~**[bug] M: callback dispatch vs `RemoveCallback`/unload race.**~~ Done (2026-12-15, fork
    `deltarune` d83ab0e): `m_RegisteredCallbacks` is now a `YkCallbackList`
    (`MI_CallbackList.hpp`). Every container access takes an SRWLOCK that is never held while a
    user callback runs. While any dispatch runs, removals (`RemoveCallback`, module unload) only
    mark entries dead and additions are queued; dispatch walks by index, and the last dispatcher
    applies the changes, also when a callback throws. A removed callback never starts after
    `RemoveCallback` returns; one added mid-dispatch first runs on the next dispatch. Equal
    priorities keep registration order. Public interface unchanged.
    `YYToolkit/tests/callback_list_test.cpp` (self-removal, nested dispatch, unload mid-dispatch,
    thread stress) runs in `tools/ci_linux.sh plugin-tests` under ASan/UBSan, TSan and clang-cl +
    wine. Checked in-game (Chapter 5, ~1500 steps, `EVENT_OBJECT_CALL` firing at the usual rate).
    It does not wait for an invocation already running on another thread, so task 18 still needs
    that before freeing a plugin's code.
22. ~~**[bug] S: `EnumInstanceMembers` returns `AURIE_OBJECT_NOT_FOUND` after a full enumeration.**~~
    Done (2026-12-17, fork `deltarune` 25d65ea): a full traversal, an instance with no members and
    an early stop (callback returned true) all return `AURIE_SUCCESS`; a failing member lookup
    returns its own error and no callback runs after it; a non-object `Instance` is still
    `AURIE_INVALID_PARAMETER`. Contract documented on the interface. The walk is
    `MI_EnumMembers.hpp`, tested by `YYToolkit/tests/enum_members_test.cpp` in
    `tools/ci_linux.sh plugin-tests` (ASan/UBSan and clang-cl + wine). Also fixed: the
    `variable_struct_get_names` fallback started the walk with null names and freed the name array
    early. The live inspector now treats only `AURIE_SUCCESS` as a complete enumeration (an empty
    instance is an empty page). Original probe log: `members=2565`, status `OBJECT_NOT_FOUND`.
    Not re-checked in a game yet.
23. **[bug] Aurie #23.** Modules that call Aurie from CRT init fail to load under Wine. Workaround
    in our plugins: no static `RValue`.
24. **[feature] M: public script lookup/hook API** (`script_hooks.hpp` is the reference) and a public
    built-in-by-index enumeration. `YYCRuntimeDump` currently scans `.rdata` strings because there
    is no index API; YYToolkit already has `YkExtractFunctionEntry` internally.
25. ~~**[feature] S: `YYTK_MINOR` bump plus a feature query**, so plugins can detect new methods
    (framework task 6).~~ Done (2026-12-17, fork `deltarune` bceec18): YYToolkit reports 5.1.
    `YYTKInterface::HasFeature(YYTKFeature)` is appended after `IsYYCRunner`; no member moved.
    IDs (append-only, `Shared/YYTK_Shared_Features.hpp`): `EXECUTE_CODE_OBJECT` (1),
    `SAFE_CALLBACK_DISPATCH` (2, task 21), `ENUM_MEMBERS_SUCCESS_STATUS` (3, task 22); 0 and
    unknown IDs are false. Plugins call `YYTK::YYTKHasFeature(yytk, id)`, which checks
    `QueryVersion` >= 5.1 first and never calls the missing slot on older builds. The DLL's answer
    is `YkIsFeatureSupported` (`MI_Features.hpp`), tested by `YYToolkit/tests/feature_query_test.cpp`
    in `tools/ci_linux.sh plugin-tests` (ASan/UBSan and clang-cl + wine). Callers: the live
    inspector reports "YYToolkit too old" for a pre-5.1 enumeration status; `gmlo::HasExecuteCodeObject`
    asks the query first and keeps the vtable probe for fork 5.0 builds. Not checked in a game.

26. **[bug] S: `screen_save` ends DELTARUNE under Proton.** `screen_save`, called through
    `CallBuiltin` from an `EVENT_OBJECT_CALL` callback, writes the PNG and then the DELTARUNE
    process ends. Nothing is logged after the call. The same call works on Dwarf Eats Mountain
    under Wine. The cause is unknown.

## Mods and tools (2026-11-08 scan)

The CheatMenu items come from `mods_examples/CheatMenu/RESEARCH.md`, which has the storage
locations and code-entry evidence for each one.

27. ~~**[feature] M: CheatMenu "Money..." page.**~~ Done and verified in-game in Chapters 2–5
    (see Done, 2026-11-13).
28. **[feature] S: CheatMenu walk/run speed.** Multiply `obj_mainchara.bwspeed`; the game derives
    `wspeed` from it every step. Restore it on toggle-off and on room change. Platformer and
    climbing sections use other objects; check them separately.
29. ~~**[feature] S: CheatMenu Light World page.**~~ Done and verified in-game in Chapter 4
    (see Done, 2026-11-13).
30. ~~**[feature] M: CheatMenu instant battle win.**~~ Done and verified in-game in Chapters 1–5
    (see Done, 2026-11-29). Scripted fights are refused: `scr_drcheat_nospare` plus the generated
    `scr_drcheat_nowin` list. The tension bonus and multi-wave encounters were not exercised.
31. ~~**[feature] M: CheatMenu flag viewer/editor.**~~ Done and verified in-game in Chapters 1–5
    (see Done, 2026-11-29). Names come from our own `data/flags.json`. Flags that aren't in the
    list show *unknown* and can still be edited.
32. ~~**[research] S: `global.debug`, encounters, room warp.**~~ Researched (2026-11-22): report in
    [`mods_examples/CheatMenu/RESEARCH.md`](../mods_examples/CheatMenu/RESEARCH.md#debug-branches-encounters-and-room-warp-roadmap-32),
    appendices in `mods_examples/CheatMenu/research/`. Verdicts: no `scr_debug()` branch runs in
    release and `global.debug = 1` is not a usable toggle; `global.encounterno` is a selector, but a
    roaming-enemy toggle is possible (untested) by cancelling `obj_testoverworldenemy`; room warp is conditional
    (save-point whitelist, visited rooms only, same world, load-style entry). Feature ratings and
    open questions are in the report.
33. ~~**[test] S: CheatMenu inside a battle**~~ Done: confirmed in-game by the owner (2026-11-14),
    including the freeze during the bullet phase.
34. ~~**[test] S: DialogueBacklog in-game test**~~ Done: confirmed in-game by the owner (2026-11-14):
    open, scroll and close in overworld and battle.
35. ~~**[feature] S: cache the loose-GML compile.**~~ Done (2026-11-14): `mods\cache\loosegml\`,
    keyed on mod file contents, mod order, vanilla `data.win`, compiler and LooseMods build
    (`modloader/loosemods/source/GmlCache.hpp`). Ch5 with three mods: 2.8–4.9 s compile → ~0.1 s.
36. ~~**[feature] M: streamed `.ogg` overrides.**~~ Done (2026-11-17): `mods\<Mod>\mus\<file>.ogg`
    replaces `mus\<file>.ogg` at run time (LooseMods hooks `audio_create_stream` and swaps the
    path; nothing is copied). Streamed `SOND` entries next to `data.win` are replaced by sound
    name through `sounds\<name>.ogg` and embedded. Later mod wins, conflicts/overrides/bad
    targets logged. Verified on chapter 5 under Proton by recording the replacement tone;
    test `compiler/tests/test_loose_sounds.py`. Docs: "Streamed music and sounds" in
    `modloader/README.md`.
37. **[feature] S: sprite size-change behaviour.** Decide the resize/origin rules for frames whose
    size differs from the original.
38. ~~**[test] S: Windows builds and the release workflow.**~~ Done (2026-11-24): all four
    `build.bat` scripts pass from a clean checkout, and `.github/workflows/release.yml` runs end to
    end on `windows-2022` (run 45353096773, release v0.1.33, commit 2ac3034).
    Originally not run since the thin-proxy change:
    `modloader/build.bat`, `loosemods/build.bat`, `modhost/build.bat`, `yyc_interop/build.bat`,
    `.github/workflows/release.yml`.
    - Progress (2026-11-24), modloader + loosemods done: `modloader/build.bat` and `loosemods/build.bat` both exit 0 from a clean
      checkout with no warnings. Tested with MSVC 14.44 (VS 2022) and SDK 10.0.26100, run through
      wine `cmd` using `VSINSTALLDIR`. The vswhere lookup can't run under wine, so it is untested;
      it is the stock pattern. The matching `build.sh` scripts pass too. Artifacts:
      - `modloader/build/version.dll` (+ `.pdb`, `.lib`): exports exactly the 16 `version.dll`
        functions in `src/version.def` and imports only `KERNEL32.dll`, as the thin-proxy design
        requires.
      - `modloader/loosemods/build/LooseMods.dll` (+ `.pdb`, `.lib`): exports `ModuleInitialize`,
        `ModulePreinitialize`, `__AurieFrameworkInit`, `__AurieIsDebugBuild` and `DllMain`.
        Imports USER32, KERNEL32, and the dynamic CRT (`/MD`: MSVCP140, VCRUNTIME140(_1), api-ms-win-crt-*).
      Fixes: `.gitattributes` checks out `*.bat` as CRLF, because cmd.exe can misparse labels in
      LF files (`build_yytk_plugin.bat` uses `goto`). `build_yytk_plugin` now fails clearly when
      the `external/YYToolkit` submodule is missing, and sets `/D_CRT_SECURE_NO_WARNINGS` like
      `build.bat`. Tracked `*.sh` files are now executable; before, `loosemods/build.sh` failed
      with "Permission denied".
    - Progress (2026-11-24), modhost + yyc_interop done: `modhost/build.bat` and
      `yyc_interop/build.bat` both exit 0 from a clean checkout, same toolchain and wine setup.
      Artifacts:
      - `modloader/modhost/build/ModHost.dll` (+ `.pdb`, `.lib`): goes to `mods\aurie\`
        (`tools/package_release.py` picks it up; `release.yml` builds it).
      - `modloader/modhost/build/HelloPlugin.dll` (+ `.pdb`, `.lib`): example plugin, goes to
        `mods\plugins\HelloPlugin\` with `modhost/example/plugin.ini`. Not in the release zip.
      - `modloader/yyc_interop/build/YYCHookDemo.dll` and `ScriptHookDemo.dll` (+ `.pdb`, `.lib`):
        example Aurie modules for `mods\aurie\`. Not in the release zip, and `release.yml` does
        not build them.
      All four export `ModuleInitialize`, `__AurieFrameworkInit`, `__AurieIsDebugBuild` and
      `DllMain`, and import USER32, KERNEL32 and the dynamic CRT. Load test on the thin-proxy
      layout (MSVC `version.dll` + AurieCore + YYToolkit + LooseMods + ModHost +
      ScriptHookDemo, launcher under Proton): ModHost loaded HelloPlugin ("1 loaded, 0 skipped,
      0 failed"), and ScriptHookDemo attached on the VM runner and finished ("demo done").
      YYCHookDemo was not run: it targets Dwarf Eats Mountain (YYC), which is not installed.
      Fix: ModHost no longer calls the deprecated `fs::u8path`, which caused three C4996
      warnings.
    - `release.yml` (2026-11-24): the push-triggered runs after the thin-proxy change already
      passed (v0.1.31 at 13570fd, v0.1.32 at 6427ca6). Nothing in the workflow pointed at
      obsolete artifacts: it builds `version.dll`, YYToolkit, the example `DeltaruneYYTK` plugin
      (shipped as `.example`), LooseMods, ModHost and the compiler, and `package_release.py`
      fails on any missing one. Changes in 2ac3034: actions moved to Node 24 majors
      (`checkout@v7`, `setup-msbuild@v3`, `setup-dotnet@v6`; this removes the Node 20
      deprecation annotation), the header comment now describes the thin-proxy build, and the
      release notes list the example mods from the zip (`_DialogueBacklog` was missing). v0.1.33
      has the same 180 entries as v0.1.32: `version.dll`, `mods/native/AurieCore.dll`,
      `mods/aurie/{YYToolkit,LooseMods,ModHost}.dll`, `DeltaruneYYTK.dll.example`, tools,
      compiler, `modloader.ini` and the three example mods. The CI `version.dll` exports the 16
      `version.def` functions and imports only KERNEL32. The yyc_interop demos and HelloPlugin
      are not in the zip (examples, by design). Follow-up: when the uncommitted modhost /
      yyc_interop WIP lands (new sources, PostHookDemo), check that CI still passes.
39. ~~**[feature] S: `log_scripts` for scripts too.**~~ Done (2026-11-17): `log_scripts` now
    also logs script calls through `gm::Observe("")` (VM), and tags each line with the loose
    mod that provides the code; `log_scripts=2` logs mod code only. Verified on the launcher
    under Proton. Docs: "Checking that your code runs" in `modloader/README.md`.
40. **[feature] M: Cheat Engine dissector follow-ups.** Symbol lookup callback (`global.gold`) and
    array element expansion (`RE/TODO.md`).
41. ~~**[test] S: RunnerCompiler spike live run.**~~ Done: live capture (Done 2026-11-13,
    `compiler/fixtures/runtime_bytecode/`), the load-time operand fixup derived from it
    (`compiler/RUNTIME_COMPILER.md` "Load-time operand fixup"), and the end-to-end smoke test on
    both runner kinds (Done 2026-11-14, `compiler/fixtures/runtime_gml/`).

## Runtime GML follow-ups (from tasks 4 and 41)

42. ~~**[feature] M: script replacement with linked code.**~~ Done (2026-12-17, t_f4284c4a):
    `gmlrt::ApplyLive(target, source, err)` / `ReplaceLive` / `RevertLive(id, err)` (GmlRuntime
    interface 1.1). Scripts are a `gm::Replace` replacement (task 2's layer, no second hook) that
    runs the linked code as the body through the runner's `VM::Exec` with the call's arguments;
    object events and other code entries get their `CCode` pointed at the linked buffer (the YYC
    compiled function cleared) and restored on revert. Replacements stack; any one can be
    reverted. Live, 100 apply/revert cycles of a script and an event: DELTARUNE launcher (VM)
    1029 checks and Dwarf Eats Mountain (YYC) 1028 checks, 0 failures, no memory growth beyond
    the game's own, before/after screenshots (`compiler/RUNTIME_COMPILER.md`, "Live
    replacement"). Untested: GML exceptions thrown inside a replaced script's linked code.
43. ~~**[feature] M: function declarations in snippets.**~~ **Done (2026-12-19):** compiled
    snippets may declare functions, constructors, `static` and struct-literal methods.
    `ObjectCompiler.Compile` writes each child entry as a `child` record (`GMLO 2`). The shared
    linker (`gmlo_link.hpp`) appends a runner script per child: a `CScript` whose child `CCode`
    shares the parent's VMBuffer at the child's offset. It finds the script table by value and
    verifies the 2023 and 2024 layouts. `push.i`/`pushref`/`call.i` relocations to a child get
    its id, and later objects call the newest declaration. Constructors are flagged as the runner
    expects; on YYC they also get CCode flag bit 1, which avoids a null free in `new`. Fixed on
    the way: `pushref` operands keep their asset-type byte, so function values work on 2024
    codegen. Live: `FunctionDeclProbe` passed 21 checks on the DELTARUNE launcher (VM) and on
    Dwarf Eats Mountain (YYC), both exiting cleanly through `game_end`
    (`compiler/RUNTIME_COMPILER.md`, "Function declarations"; `compiler/tests/test_gml_functions.py`).
44. ~~**[feature] M: compile context from the live runner.**~~ **Done (2026-12-19, t_122b9bb5):**
    the runtime compiler takes every name from the running game. `LiveContext.cs` implements
    Underanalyzer's `IGameContext` (with `IBuiltins` and `IGlobalFunctions`) over a lookup callback
    into GmlRuntime: built-ins and scripts through `Code_Function_Find` (so ModHost's `modloader_*`
    and other run-time built-ins count), assets through `asset_get_index`/`asset_get_type` with
    their runtime ids (game thread). Exports `RuntimeExports.SetLiveContext`/`CompileLive`; the
    owner uses them when the compiler has them, else `CompileObject` (`GMLRT_CONTEXT=datawin`
    forces that). Only the code generation profile (version, flags, audio group names) still comes
    from the data.win, read once and cached in `mods/cache/gmlrt/`; with a cached profile no
    data.win is read. Offline: `GmlObjectCompiler --live` gives identical objects to the data.win
    context on both test games (`compiler/tests/test_gml_live_context.py`). Live: `LiveContextProbe`
    passed 16 checks on DELTARUNE chapter 1 with CheatMenu (VM: `scr_drcheat_*` compile to
    `call.i`, the mod's object/sprite/sound resolve with runtime ids; a data.win-context control run
    fails on them) and 14 on Dwarf Eats Mountain (YYC: game script call, 2024 asset references)
    (`compiler/RUNTIME_COMPILER.md`, "Live compile context").
45. **[test] S: YYC script values.** Only `call.i` of a script is lowered. A script used as a value
    (`push.i` of its id, `method()`, `callv`) is linked unchanged and untested on YYC. On 2024
    codegen such values are `pushref` script references, linked correctly since 43 (declared
    functions as values pass on YYC); game scripts as values are still untested.
46. ~~**[feature] S: a GmlRuntime plugin with a public interface.**~~ Done (2026-12-15): one
    runtime per process, published as the Aurie interface `GmlRuntime` (first `gmlrt::Init` wins,
    later plugins attach, as with `GmScriptHooks`). It owns the CLR, the linker with its link cache
    and string table, and the compile cache; `modloader/include/gml_runtime.hpp` is the client, the
    implementation `modloader/gml_runtime/source` (moved from RunnerCompiler, which now attaches
    like any user). Verified with RunnerCompiler plus the test plugin GmlRuntimeProbe on the
    DELTARUNE launcher (VM, Proton; the probe owned it) and Dwarf Eats Mountain (YYC, Wine;
    RunnerCompiler owned it): one `coreclr.dll`, all checks passed, a snippet compiled by one
    plugin was a cache hit for the other (`compiler/RUNTIME_COMPILER.md` "Runtime GML API").
    The editor's RuntimeBridge attaches with the "Apply live" work (task 16).
47. ~~**[feature] M: per-mod config and data folders, BepInEx-style.**~~ **Done (2026-12-17):**
    framework t_bd9dfca1, DialogueBacklog port t_33d3cfc6 (below). The DialogueBacklog transcript
    is written to the game's save folder, which under Proton is deep inside the Wine prefix; the owner
    found that the one real problem (2026-11-14). Generalise it so any mod gets local storage:
    - Layout, like BepInEx's central `BepInEx/config/` (so updating or deleting a mod's folder never
      wipes user settings): `mods/config/<ModId>.ini` for settings and `mods/data/<ModId>/` for
      everything else a mod saves (`logs/`, transcripts, caches). The loader creates them on demand.
    - Native GML functions registered by the loader, so GML mods can use them on VM and YYC games,
      e.g. `modloader_config_path(mod_id)` and `modloader_data_dir(mod_id)`, plus write helpers if
      GameMaker's file sandbox blocks paths outside the save folder. Built-ins are added with the
      runner's `Function_Add` (RE/04_builtin_functions.md); the runtime-GML linker already resolves
      built-ins by name, so code compiled at run time can call them too.
    - ModHost's native plugins get the same paths (`GetPluginInfo().configPath` moves to
      `mods/config/<id>.ini`; add a data dir), so GML mods and native plugins share one convention.
    - First user: DialogueBacklog (transcripts to `mods/data/DialogueBacklog/logs/`, settings to
      `mods/config/DialogueBacklog.ini`, migrating the old files from the save folder once).
    Cards: research t_36d7f648 -> implementation t_bd9dfca1 -> DialogueBacklog port t_33d3cfc6
    (all parked; start manually).
    **Research done (2026-11-17), decision in `docs/mod_storage.md`.** It was static analysis of
    both runners; the live test is in t_bd9dfca1.
    - **Module:** ModHost owns it all: path rules (`Storage`), built-ins and the sandbox detour.
    - **Registering the built-ins:** found by string, not address. A detour on
      `Register_AllBuiltinFunctions`, installed in `ModulePreinitialize`, calls `Function_Add`
      after the original returns. That is before the `FUNC` chunk is resolved. Calling it earlier
      breaks DEM's hash map; calling it later breaks data.win bytecode.
    - **GML functions:** `modloader_config_path`, `modloader_data_dir`, `modloader_log_dir`. Each
      returns an absolute path, or `""` as the save-area fallback.
    - **Sandbox:** GML cannot write into the game folder on either runner. DELTARUNE rewrites
      game-folder paths into `%LOCALAPPDATA%` even though its `DisableSandbox` bit is set; DEM's
      sandbox is on. Decided fix: one detour on the save-path mapper that passes
      `mods\config\` and `mods\data\` through unchanged, instead of native write helpers.
    - **Compiler:** declares the three names in UTMT's `BuiltinList`.
    - **Native plugins:** `PluginInfo.configPath` moves to `mods\config\<id>.ini`, migrated
      once; a new `dataDir` field and `GetConfigPath`/`GetDataDir` methods are appended.
    - **YYToolkit:** an `AddBuiltinFunction` goes to the fork only after the ModHost version is
      verified in game.
    ~~**Framework part**~~ **done (2026-12-15, t_bd9dfca1):** ModHost 1.1 (`Storage`, `GmlBuiltins`,
    `SandboxHook`), the compiler declarations (LooseModCompiler, runtime GML) and the `PluginInfo`
    move with migration. Verified live: a GML snippet in `mods\StorageProbe` wrote, appended and read
    back `mods\data\StorageProbe\logs\probe.txt`, round-tripped `mods\config\StorageProbe.ini`,
    created a folder and got `""` for bad ids. This ran on DELTARUNE (VM, loose GML in the launcher
    data.win) and Dwarf Eats Mountain (YYC, runtime GML through RunnerCompiler); HelloPlugin's old
    `config.ini` was moved on DEM. Still open: the YYToolkit `AddBuiltinFunction` upstream step.
    ~~**DialogueBacklog port**~~ **done (2026-12-17, t_33d3cfc6):** transcripts in
    `mods\data\DialogueBacklog\logs\dialogue_log_chN.txt` and the key setting in
    `mods\config\DialogueBacklog.ini` (`scr_drbacklog_storage`). The old save-folder files are moved
    once, when the new one is missing. The calls sit in a `try`, so an older loader, whose compiler
    turns them into variable calls that throw, keeps using the save folder. Verified in Chapter 5
    under Proton:
    - with an old `ImportLooseMod.csx` (no built-in declarations), the mod fell back to the save
      folder and logged normally;
    - with ModHost 1.1 and the current compiler, the 165,536-byte Ch5 log and the INI moved
      (prefix byte-identical) and new lines landed in the new file;
    - after a relaunch, 500 lines reloaded from the new file.
48. **[idea] M (optional, later): DialogueBacklog character portraits** next to speaker names.

## Loose files on other games (from `docs/loose_files_other_games.md`)

Evidence: `RE/11_file_io.md` (file I/O, signatures) and `RE/12_yyc_assets_and_code.md` (assets and
code on YYC). All YYC results so far come from Dwarf Eats Mountain (task 10).

49. **[bug] M: ImportLooseMod breaks sounds in audio groups.** It moves a replaced sound to the
    default group, which stops a GM 2024.14 game at load ("An audio asset from the given audio
    group with the given index could not be found"). Replace the entry inside `<group>.dat`
    instead (`tools/audiogroup_dat.py` has the format), have LooseMods serve the patched group file
    through the `ReadEntireFile` hook like data.win, and set `SOND.AudioLength` on 2024.6+
    data.win formats. Fallback: a placeholder `SOND` that keeps the old (group, index). Check that
    DELTARUNE's default-group sounds still work.
50. **[feature] S: runner line in the LooseMods log; `code\` off on YYC.** In
    `ModulePreinitialize`, read data.win's chunk list: no `CODE` chunk means YYC. Log runner kind,
    the exe SHA-256 (truncated), PE `TimeDateStamp`/`SizeOfImage`, and "tested build" or
    "untested build" from the table in `docs/loose_files_other_games.md`. The hash never turns a
    feature off. On YYC, log that `code\` has no effect and skip the compile when a mod has only
    code. Cross-check the kind with `IsYYCRunner` in `ModuleInitialize`.
51. **[test] S: asset mods on DEM through LooseMods.** A `sprites\` mod and an added file, end to
    end through the hooks (RE/12 only tested a pre-patched data.win; the added-file path was only
    run on DELTARUNE). Also run the `mus\` path swap on DEM.
52. **[feature] M: YYC event append/replace with loose GML.** Run linked code from the
    `EVENT_OBJECT_CALL` callback, skipping the original for a replace. Script replacement with
    linked code is task 42.
53. **[feature] S: audio remap hook for live sound replacement.** Swap the sound argument of
    `audio_play_sound*`, `audio_sound_length` and related built-ins for a replacement's handle,
    so the editor's liveAssets can replace an embedded sound under its existing index
    (RE/12 section 3).
54. **[bug] S: DEM audio-group reads logged as `-> 0 bytes`.** LooseMods' log shows the
    `audio*.dat` reads with size 0, probably because the caller passes a NULL `out_size`. Check
    that an override of a group file still gets the right size (needed by 49).
55. **[test] S: font replacement.** A `FONT`/`TPAG` patch on both runners, and
    `font_replace_sprite[_ext]` at run time. DEM draws text through Scribble, so check its glyph
    cache too.

## 32-bit and older GameMaker runners (GMS 1.4, UNDERTALE)

Goal: the modloader works on more GameMaker versions, not only 2.3+ x64. First target: UNDERTALE
(GMS 1.4, 32-bit, bytecode 16). Scan and gaps: `RE/13_undertale_runner.md`, `tools/runner_scan.py`.
Cards (all parked; each waits for the ones before it): t_4fab24ea (56) -> t_df767427 (57) and t_b9edafc1 (58)
-> t_5838c113 (59) -> t_aba806c5 (60) -> t_5456c1e1 (61) and t_7ee05d02 (62).

56. ~~**[research] M: runner families and the port's base.**~~ **Done (2026-12-17, t_4fab24ea):**
    `docs/runner_families.md` (family matrix, per-layer struct/convention table with addresses for
    UNDERTALE, DELTARUNE and DEM, recommendation) and `RE/14_undertale_structures.md` (UT runner
    structures, every anchor resolved by `tools/ida/ida_gm14_resolve.py`). `tools/runner_scan.py
    --sweep` found three local GameMaker games (UT 1.4 x86, DELTARUNE 2022.8-2023 x64 VM, DEM 2024+
    x64 YYC); none for GMS2 2.0-2.2 or 2.3-2022.6. Decision: **upstream Aurie x86 + our own
    family layer** (`runner_family.hpp` offset tables + a GmCore interface with the YYTK subset
    we use). No YYTK port: YYTK Next unloads itself on UT (no `YYRunnerInterface`) and is
    2.3-typed throughout. No YYTK Legacy: not Aurie-based, has a separate plugin API, unmaintained. UT starts
    under Proton in a private prefix (vanilla start check).
57. **[feature] M: 32-bit bootstrap proxy.** x86 `version.dll` from the same source, modules picked
    by process architecture, x86 in the release zip and Linux CI (32-bit Wine smoke). Ship
    upstream `AurieCore-x86.dll` 2.0.2 (same version as our x64 AurieCore) in the x86 module
    folder; check that its early-launch detection works under Proton with our
    `NtQueryInformationThread` fix (MinHook x86 needs `hde32`). The clang-cl sysroot has only
    x86_64 libraries; add x86 libraries (`xwin` or `tools/msvc_sysroot.py`) and an i686 target to
    `tools/clang-cl-env.sh`. Do not ship YYToolkit on x86 (it unloads itself on 1.4).
58. **[feature] M: x86 and per-family resolvers.** `image_scan.hpp` x86 code references and function
    bounds without `.pdata`; per-family anchor tables; same rules in the Python tools. The 1.4
    anchors are known (`RE/14`, last table): sandbox string with `\n`; `"RunnerLoadGame: %s\n"`
    instead of `"not in bundle"`; CCode RTTI vtable writers instead of the code-list string;
    `05 60 79 FE FF 50 E8` for `Script_Data`; the handler table found by `[0x19] == DoCall`. Add
    `runner_family.hpp`: run-time family detection and offset tables (CCode, VMBuffer, VMExec,
    frame, CScript, 80-byte built-in entries, RValue kinds) and the x86 calling-convention typedefs.
59. **[feature] M: loose-file mods on GMS 1.4.** LooseMods x86, data.win handover (or `-game`),
    bytecode-16 compile, sprites, sounds, loose `.ogg`; an UNDERTALE sample mod. UT's
    `ReadEntireFile` has the same `(path, int* size)` shape and `RunnerLoadGame` reads the game
    file through it, so the x64 handover design applies unchanged.
60. **[feature] L: runtime layer on x86 / pre-2.3.** Built-ins, variables, instances, script hooks
    and ModHost (plugins, mod-storage built-ins) on UNDERTALE. First add **GmCore**: the YYTK
    subset our code calls (`CreateCallback`, `CallBuiltin[Ex]`, `GetGlobalInstance`,
    `Get/SetBuiltin`, `GetScriptData`, `GetNamedRoutineIndex/Pointer`, `GetVariableSlot`,
    `GetInstanceMember`, `EnumInstanceMembers`, `ExecuteCodeObject`) as one Aurie interface.
    On x64 it forwards to YYTK; on 1.4 it is native (`Code_Function_Find` + `the_functions`, a
    `Code_Execute` detour, `g_pGlobal`, YYObjectBase slots, `Script_Data`, `VM::Exec`). Then
    move `vm_hooks.hpp`/`script_hooks.hpp`/ModHost onto it. 1.4 differences: no frame magic,
    `exit` returns real 0, VMExec has no `CCode*`, no argument padding.
61. **[feature] M: runtime GML on bytecode 16.** `CompileAndRun` on UNDERTALE, with `VM::Exec`
    (cdecl, 9 args) in place of YYTK `ExecuteCodeObject`. The gmlo operand fix-up needs a bytecode-16
    rule set, and the built-in ids come from the 80-byte table.
62. **[feature] M: Runner Studio and an example mod on x86.** Read-only live inspector on 1.4 and a
    small UNDERTALE cheat/example mod in the release. Instances come from the id hash map, and
    variables from YYObjectBase slots (VARI id - 100000) through GmCore.
63. **[test] M: GMS2 2.0-2.2 (x86/x64) and 2.3-2022.6 runners.** No local game exists for either
    family (`runner_scan.py --sweep`). When one is available, run the sweep and `RE/14`-style
    anchor checks, then add its offset table to `runner_family.hpp`. No card yet.

64. ~~**[test] S: one real Runner Studio combined session.**~~ **Done (2026-12-17,
    t_6c973dc4):** on DELTARUNE Chapter 2 (VM, Proton), one Runner Studio connection enabled
    Tier B writes, changed disposable `global.tierb_real` 1.5 → 3.25 with same-turn readback,
    and conditionally restored it to 1.5. In that **same connection**, the Scripts tab showed
    48 counted rows; `gml_Script___view_get` had 54,094 calls (VM supplies no native address).
    The test DLL and `TierBTest` fixture were removed and the prior DLL's SHA-256 was restored.
    Full record: [`editor/LIVE_INSPECTOR_PLAN.md`](../editor/LIVE_INSPECTOR_PLAN.md#combined-scripts--tier-b-session-roadmap-64).
65. ~~**[bug] S: Wine Runner Studio registry identity and write-mode labels.**~~ **Done
    (2026-12-19, t_a09ad1b4, `f84c853`):** the registry used wineserver's Unix PID/start time, so
    exited games and different prefixes could collide. The relay now writes
    `RunnerEditor-<wine pid>-<scope>.json` (scope = 128-bit SHA-256 of the prefix path, which is
    never written), and discovery lists an entry only after an authenticated `RUNNER-RELAY/1`
    ping/pong, so an exited launcher's wineserver-held listener is hidden. The Runtime panel mode
    and workspace header follow the write-session state. Live-checked on DELTARUNE across a
    launcher → Chapter 2 switch; details in `editor/runtime/README.md` ("Security and lifecycle
    limits", Linux registry entries).
66. ~~**[test] S: Runner Studio tests close without a person.**~~ **Done (2026-12-19,
    t_64382c2d):** a ROADMAP 16 script-editing test left a dirty buffer and waited on the
    native *Discard and close* prompt until the owner clicked it. Automated launches (UI tests,
    `live-probe.cjs`, `tests/live/`) now go through `editor/scripts/studio-automation.cjs`:
    `--test-discard-unsaved-on-close` (honoured only with an automation debugging port,
    `editor/lib/close-guard.cjs`), a 10 s bounded close that kills and fails, and cleanup that
    survives failures. E2E covers a dirty GML buffer after Apply live closing without a prompt
    and a normal launch still prompting (dialog stubbed).
67. **[test] S: script panel on YYC, and counts past 64 scripts.** Task 15's Scripts tab is
    live-verified only on VM (task 64). Run it on a YYC game (Dwarf Eats Mountain) with Tier B
    writes in the same connection and check names, call counts and native addresses. On YYC,
    counting goes through GmScriptHooks' detour pool (`MaxYycObserved = 128` in
    `modloader/yyc_interop/include/script_hooks.hpp`, of which counting takes at most
    `MaxYycCounted = 64` so script replacements keep free slots; task 16), so a game with more
    hot scripts shows at most 64 counted rows. Since task 16 RunnerEditor enables counting in the
    first game-thread callback: creating the detours in `ModuleInitialize` deadlocked on YYC.
    Decide whether to grow the pool, count on demand for the visible or
    filtered rows, or mark the list as capped in the panel. No card yet.
68. ~~**[feature] L: decompile live VM code (t_2d58092d).**~~ **Done (2026-12-21).** Live on
    DELTARUNE Chapter 5: the owner decompiled scripts in Runner Studio; the first run's failures
    (extension function ids >= 500000, user variable names) were fixed in `1242dc5`, after which the
    eight failing entries decompiled; Save to mod (`416de11`) was checked with the real game and UI
    (`gml_GlobalScript_scr_debug` written to `<mod>/chapter5_windows/code/`). Runner Studio's Scripts tab can **Decompile
    live code** of a script or a typed code entry name (`gml_Object_*`). The game copies that
    entry's current CCode/VMBuffer bytecode on the game thread, after checking every pointer, the
    code kind, the compiled-function field (must be null), the length and the readability of the
    whole buffer. `modloader/include/gmlo_unlink.hpp` turns it back into a linkable object with the
    runner's own names (`runner_names.hpp`: built-in variable table, the user variable name table,
    the built-in function table, the script table, the string table). The in-process compiler's
    `DecompileLive` export (`compiler/GmlObjectCompiler/ObjectDecompiler.cs`, Underanalyzer over
    the live compile context of task 44) decompiles it; no data.win is read. GmlRuntime interface
    1.2 (`gmlrt::DecompileLive`), GmScriptHooks 1.4 (`ReplacementCount`: a script replaced natively
    by another plugin is refused) and a read-only `decompile` op on `RunnerLive-<pid>` (same nonce,
    never remembered, VM only; YYC answers `unsupported`). The editor opens the result in a
    transient buffer labelled **Decompiled live VM code**: Apply live and Revert live use the
    task 16 flow, Save replaces a matching loose file of the open mod after confirmation or else
    offers Save to mod (pick or create a mod folder; `<mod>/<data.win folder or all_chapters>/code/`),
    and code this editor applied offers the retained source instead. Synthetic tests: unlink
    round trip over the compiler fixtures plus malformed buffers (`unlink_test.cpp`, CI),
    decompile → recompile equivalence (`compiler/tests/test_gml_decompile.py`), the protocol
    (`live-code.cpp`, `runtime.test.cjs`) and the UI handoff (`ui.e2e.cjs`). Not run live: edit +
    Apply + Revert of a decompiled buffer in the game and the YYC unsupported message on Dwarf Eats
    Mountain (both covered by the synthetic UI test). Follow-up: the VM script debugger
    (t_921ec0fd) builds on this.
69. ~~**[feature] M: game automation protocol (t_20e08a21).**~~ **Done (2026-12-21).** Opt-in
    `RunnerAuto-<pid>` channel (`[editor] automation=1` or `RUNNER_AUTOMATION=1`), no new transport:
    the same-user pipe on Windows, relay channel `auto` under Wine/Proton. A session nonce is needed
    for every request, plus a per-session `enable input,eval`. Ops: `state`, `keys` (runner
    `keyboard_key_press/release` at `EVENT_FRAME`), `wait` (room / instance / global / on-screen text
    / frames, up to 120 s), `text` (double-buffered `draw_text*` capture) and `eval`
    (`gmlrt::CompileAndRun`). Synthetic tests: `tests/automation-protocol.cpp`. Live, headless
    (`DR_HEADLESS=1 RUNNER_AUTOMATION=1 scripts/dr_game.sh start`, release v0.1.64 MSVC DLL):
    - launcher `text` lists the chapter rows;
    - two `keys z:3` opened Chapter 5 (new process, dataDir `chapter5_windows`);
    - `wait global.chapter == 5` was met in `PLACE_MENU`, and `eval global.chapter` returned 5;
    - `text` returned the save-file menu (file name, time, `Flower Castle - Right Diner`, Copy/Erase);
    - a 1500 ms wait timed out with the last value observed.
    Client/CLI: t_2d94c50f. Test migration: t_3efe3d7f.

## What goes upstream (proposed policy)

Decided 2026-11-08: ModHost lives in this repo.

Send upstream (YYToolkit/Aurie) only what is:
- generic, i.e. useful to any YYToolkit user and not tied to DELTARUNE or to our loader;
- small;
- verified in a game.

How:
- **Bug fixes:** PR directly, with the evidence (done for #85–#89).
- **New API:** open an issue first, then the PR (done for #90 → #91).
- **Pacing:** do not open more PRs while #85–#91 have had no response. Keep stacking them on the
  fork's `deltarune` branch instead, which this repo already pins.

| Work | Where | Why |
|---|---|---|
| Callback dispatch race (task 21, fixed on the fork: d83ab0e) | upstream PR, once the open ones get a response | bug in YYToolkit itself |
| `EnumInstanceMembers` status (task 22, fixed on the fork: 25d65ea) | upstream issue first | behaviour change; maintainer's call |
| `YYTK_MINOR` bump + feature query (task 25, done on the fork: bceec18) | upstream PR together with #91 | only matters once new methods exist |
| Script lookup/hook API (task 24) | upstream issue with `script_hooks.hpp` as the reference; PR only if wanted | large, opinionated API |
| Aurie #23 fix | upstream PR if the maintainer picks an approach | design choice in Aurie |
| ModHost, RunnerEditor, loader, interop headers, DELTARUNE parts | this repo | framework layer on top of YYToolkit, like BepInEx |
| `yyc_vm_probe`, dumpers | this repo | research tools |
