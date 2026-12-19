# In-game test session (DELTARUNE under Proton)

How the in-game tests for ROADMAP tasks 33, 34 and 14 were run, and what they found.

## Summary

| ROADMAP | Test | Result | Verified by | Evidence |
|---|---|---|---|---|
| 33 | CheatMenu inside a battle (incl. freeze during the bullet phase) | **Pass** | Owner, in game, 2026-11-14 (t_ac5d7b59) | ROADMAP 33 |
| 34 | DialogueBacklog: open, scroll, close in overworld and battle | **Pass** | Owner, in game, 2026-11-14 (t_ab18f3a0) | ROADMAP 34, `RE/TODO.md` |
| 14 | Runner Studio reconnect after a chapter transition | **Pass**: 7/7 transitions plus 1 Return to Title, 1.3–21 s, live read correct each time | Probe + operator, 2026-12-17 (t_0613158a) | `docs/testing/evidence/roadmap14/` |

All three are marked done in `docs/ROADMAP.md`.

### Outstanding issues

- **ROADMAP 14 follow-up (DLL):** `editor/runtime/source/TcpRelay.cpp` `UnixIdentity()` records
  wineserver's PID and start time under Proton, not the game's. The client works around it by
  probing each bridge. Not urgent.
- **DialogueBacklog:** some details are still untested in game; they are listed in `RE/TODO.md`.
- **Test driver:** xdotool's key-up can get lost across `game_change`. Send `xdotool keyup z`
  after a transition key (handled in the notes below; not an editor or game bug).
- **Unexplained exit:** the game exited normally once between runs 3 and 4 (04:42:09). Probably
  closed by the operator; not reproduced.

### Restore verified (2026-12-17, t_e1ae7712)

- No game, Proton or wineserver processes were running before the check.
- `md5sum -c manifest_before.md5` over the install (without `mus/`) passes for all 16,839 files,
  with no extra and no missing files. This includes `data.win` and all five
  `chapterN_windows/data.win`.
- The prefix save folder, `mods/aurie` and `mods/modloader.ini` are byte-identical to the backup
  (`diff -r`, `cmp`).
- The game was not launched again afterwards: any launch rewrites the loader logs and
  `runnercompiler` caches, which would undo the verified state.
- The backup is kept outside the repo as `t_0613158a_backup/` (the working copy plus a durable
  copy in a local backups folder). It holds `manifest_before.md5`, `manifest_after.md5`,
  `manifest_restored.md5`, `saves/`, `aurie/`, `modloader.ini` and the loader logs.

## Setup

- Launch: `scripts/dr_game.sh start` runs Proton directly (not `steam -applaunch`) and holds a
  lock so only one game instance runs. `key <keys…>` sends xdotool keys to the game window,
  `shot <file>` screenshots it (ImageMagick `import` works again), and `stop` ends the game and
  the prefix's wineserver.
- Runner Studio: `editor/scripts/live-probe.cjs` starts the real editor through Playwright,
  connects through **Connect → Inspect process N** as a user would, and opens the Runtime
  Explorer. It then writes every status/process/room change and every editor log line (with
  the editor's own timestamp, `at`) as JSON lines. In each process+room it reads a global live
  (`--global chapter`). The probe never reconnects on its own. It launches the editor through
  `editor/scripts/studio-automation.cjs`: on stop it closes without the unsaved-changes prompt
  (`--test-discard-unsaved-on-close`), and a close that takes over 10 s kills the editor and
  logs `probe-error` instead of waiting for someone to click a dialog.
- Installed bridge: the existing `mods/aurie/RunnerEditor.dll` (TCP relay build, 2026-11-06).
  Nothing in the install was replaced.
- Backup and restore: before the run the save folder (`…/compatdata/1671210/pfx/…/AppData/Local/DELTARUNE`),
  `mods/aurie`, `mods/modloader.ini`, the loader logs and an md5 manifest of the whole install
  (without `mus/`) were backed up. Afterwards everything was restored. The restored manifest is
  identical to the original and the save folder matches the backup byte for byte. The run
  itself had only changed logs, `runnercompiler/*.bin` caches, `filech3_9` and the dialogue logs.

## ROADMAP 33 and 34 (CheatMenu in battle, DialogueBacklog)

The owner verified both in game on 2026-11-14 (t_ac5d7b59, t_ab18f3a0): **pass**. Untested
DialogueBacklog details are listed in `RE/TODO.md`.

## ROADMAP 14: Runner Studio reconnect after a chapter transition — **pass**

DELTARUNE switches chapters with `game_change`, which starts a new Windows process with its own
PID and its own RunnerEditor bridge (new registry entry `~/.cache/runner-studio/RunnerEditor-<pid>.json`).
The old process stops sampling and exits a few seconds later.

### Results

Times come from the editor's log timestamps. "Detect" is the time from the key press to
*Reconnecting…*. "Reconnect" is the time from *Reconnecting…* to *Connected*. Runs 1–3 used the
editor before the timing fix below. For those runs the probe's scrape time is shown where the
editor stamp was not yet recorded.

| # | Transition | Old → new PID | Detect | Reconnect | Live read after reconnect |
|---|---|---|---|---|---|
| 1 | launcher → Chapter 5 (Play) | 452 → 924 | 8.2 s | 21.2 s (12 s of it is loose-GML compile in the new process) | globals reload; `global.chapter` = 5 in `room_dw_fcastle_second_diner` |
| — | Chapter 5 Return to Title (`game_restart`) | 924 → 924 | no drop | — | `global.chapter` = 5 in `room_legend`, `PLACE_MENU` |
| 2 | Chapter 5 → Chapter Select | 924 → 1716 | 0.8 s | 1.3 s | 110 launcher globals |
| 3 | launcher → Chapter 5 | 1716 → 844 | — | 6.7 s | `global.chapter` = 5 in `PLACE_MENU` and the diner |
| 4 | Chapter 5 → Chapter Select | 844 → 2484 | ≈0 s (see notes) | 4.0 s | 110 launcher globals |
| 5 | launcher → Chapter 2 | 2484 → 2932 | — | 8.3 s | `global.chapter` = 2 in `room_dw_city_hacker` |
| 6 | launcher → Chapter 3 (fixed editor, fresh game) | 436 → 868 | 5.7 s | 5.5 s | `global.chapter` = 3 in `room_legend`, `PLACE_MENU` |
| 7 | Chapter 3 → Chapter Select (fixed editor) | 868 → 1564 | — | 2.2 s | 110 launcher globals |

Every transition reconnected without user action. There were no renderer errors or exceptions
in any run, and no game errors in `mods/modloader.log`. The operator watched the run and also
checked reconnection by hand in all chapters ("the reconnect works with all chapters").

Evidence: `docs/testing/evidence/roadmap14/*.jsonl` (raw probe output). Look for
`"event":"editor-log"` lines with `lost` / `Reconnected`, and for `"event":"live-read"`.

### Notes

- Some reads show `missing` with *Refresh to load fields*. These are reads that a room change
  (`ROOM_INITIALIZE` → `room_legend` → `PLACE_LOGO` → `PLACE_MENU`) cut off. The explorer clears
  its values on every room change, as designed. The probe then reads again in the next room.
- Transition 3 started by itself, and transition 5 skipped the confirmation: one `z` press was
  seen as held through the chapter switch (xdotool's key-up got lost while the window was
  replaced). Run `xdotool keyup z` after a transition key. This is a test-driver issue, not an
  editor or game issue.
- In transition 4 the old process stopped sampling just before the key press. This happened
  right after a window screenshot, which can stall the game briefly. The editor treated it like
  any loss.
- The game process exited once on its own between runs 3 and 4 (`process exiting`, a normal
  exit, 04:42:09). The cause is unknown; it was probably closed by the operator.

### Fixes made during the test

- `editor/ui/studio.js` (automatic reconnection, finished from the earlier WIP): on a lost
  sample the editor shows *Reconnecting…* instead of disconnecting. It keeps the lost PID and
  adopts exactly one runtime that was not discovered at connect time. With several new runtimes
  it asks the user to choose. It gives up after 180 s, and Disconnect stops it.
  Changes from this run:
  - The lost-PID retry and discovery now run in parallel. Before, every tick first waited up to
    the 1.2 s request deadline on the dead process.
  - The *after X s* in the log is measured when the new process is adopted. Before, it was
    measured at the start of the tick and reported low.
  - Log lines carry a timestamp (`data-time`, tooltip).
- `editor/lib/runtime.cjs` (Linux discovery): under Proton every registry entry's
  `unixPid`/`unixStart` is **wineserver's**. Wine serves the DLL's read of `/proc/self/stat`
  from wineserver. wineserver also keeps exited processes' listening sockets open. As a result,
  every old chapter process stayed listed in **Connect** while the prefix ran (6 entries for 1
  live game in this run). Discovery now treats a wineserver identity as unknown. It lists such
  an entry only when the bridge answers a snapshot request, and it checks all entries in
  parallel. After the fix: 1 entry, about 1.2 s.
- `editor/package.json`: `npm run test:ui` now runs the two Electron test files one after the
  other (`--test-concurrency=1`). Run in parallel on a loaded machine they timed out.

Tests: `npm test` 89/89. `node --test tests/ui.e2e.cjs` 9/9, including the new synthetic
chapter-change test (follows the one new process, never adopts a pre-existing one, resumes the
same PID, Disconnect stops it). `tests/writes.e2e.cjs` 1/1.

### Open follow-up

`editor/runtime/source/TcpRelay.cpp` `UnixIdentity()` should record the game's own Unix PID,
not wineserver's. With the client-side probe this is not urgent.
