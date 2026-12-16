# Live Tier B write checks

Scripts that check Tier B scalar writes (ROADMAP 13, `editor/LIVE_INSPECTOR_PLAN.md`) against a
running game. They are not part of `npm test`: they need a running game with the new
`RunnerEditor.dll` installed. They were written for DELTARUNE Chapter 2 (VM). The helpers in
`lib.cjs` are generic, but the scripts use DELTARUNE object names (`obj_mainchara`, `obj_marker`, …).

| File | Checks |
|---|---|
| `TierBTest/` | Fixture mod. Copy it to `<game>/mods/TierBTest/`. It creates disposable `global.tierb_*` values (real, int32 via `buffer_peek(buffer_s32)`, int64, bool, string) and an `obj_marker` instance holding the same five types. It also writes what GML itself reads into `global.tierb_obs` / `global.tierb_obsi` and draws that at the top left. Setting `global.tierb_kill` to `true` destroys the marker. |
| `globals.cjs` | One global write per type, then the GML observer, a refresh and a restore. |
| `instances.cjs` | Instance dynamic variables (marker and game objects), Kris's walk speed (`bwspeed`), and all 15 writable builtins on `obj_mainchara`, each restored afterwards. |
| `edges.cjs` | Invalid input (editor side and sent raw to the runner), type mismatch, stale value, room/session guards, a missing instance or ID reused by another object, read-only builtins, a destroyed instance, a duplicate request ID, rapid writes, a 50-write chain, and a 511-byte string. |
| `room.cjs` | A real room change between the read and the write. Kris must stand next to the door he entered by; pass the arrow key that walks him through it (default `Right`). |
| `ui.cjs` | Runner Studio itself (Playwright/Electron): Enable writes, inline edits with readback, an invalid edit, the write history, Undo, an instance builtin, and a reconnect returning to read-only. |

Run them from this directory with `node <script>.cjs`, with the game in an overworld room (for
example Chapter 2's `room_dw_city_hacker`). Environment variables:

- `LIVE_PID`: the Windows PID to use. By default the newest discovered runtime is used.
- `DR_GAME`: path to a script with a `shot <file>` subcommand, used for screenshots.
- `LIVE_OUT`: the screenshot directory (default `$TMPDIR`).

Keys are sent with `xdotool` (Linux/X11).

Remove `mods/TierBTest` again afterwards. The modloader compiles mods when the game starts, so
adding or removing the mod needs a game restart.
