# Live Inspector: read-only browsing and Tier B scalar writes implemented; later tiers planned

**Decision:** live variable inspection/editing is a first-class Runner Studio work
stream. It does not depend on live sprite, sound, or script replacement succeeding.
Do not declare asset replacement impossible: each feature is separately negotiated
and verified per runner/build.

The installed connector now supports **read-only globals/instances inspection**,
using a separate v2 request endpoint alongside unchanged v1 telemetry. Browsing is
verified live in DELTARUNE launcher and Chapter 3. **Tier B scalar writes are
implemented** (ROADMAP 13): a separate `RunnerMutate-<pid>` endpoint, editor
authorization per connection, expected-value checks, same-turn readback and
conditional undo (protocol in `runtime/README.md`, "Scalar write pipe"). They pass the
synthetic native, transport, interop and UI tests and are live-verified on both VM
(DELTARUNE) and YYC (Dwarf Eats Mountain) below. A real combined session with the Scripts
panel (ROADMAP 15) passed on VM (ROADMAP 64, below). Nested expansion, watches and freezes
remain plan, not shipped support.

## Reference and interaction model

Reference: [UnityExplorer](https://github.com/sinai-dev/UnityExplorer), especially
its README sections Object Explorer, Inspector, and Clipboard. Use its browse,
filter, expand, explicitly apply, and inspect-result workflow. Keep Runner Studio's
modern GameMaker-style desktop layout rather than porting UnityExplorer's overlay.

UnityExplorer's Unity/C# reflection backend is not a GameMaker backend. Implement
GameMaker runtime objects and RValues through YYToolkit and verified hooks; do not
promise reflection into every native field or compiled local variable. No source
from UnityExplorer is incorporated by this plan.

## User-facing workspace

A Runtime Explorer beside the existing file Asset Browser:

- **Globals**: searchable runtime-exposed global variable names and values.
- **Current room**: live instances grouped by object asset, with instance IDs;
  persistent instances remain identifiable but are not assumed immortal.
- **Inspector**: Name | Type | Current value | Pending value | Writable/reason.
- **Watch list**: pinned variables with opt-in bounded refresh, visible sample age,
  and a clear disconnected/stale state. Refresh must not overwrite pending edits.
- **Edit controls**: Apply explicitly commits one field; Escape/Cancel discards the
  pending edit. Display the actual readback, not merely the submitted text.
- **History**: old value, requested value, resulting value, target, and outcome.
  Undo is conditional restoration of a value, not reversal of gameplay side effects.

This makes HP, currency, flags, movement values, and other *exposed* game state
editable without recompiling a script or rebuilding a data.win. These are examples,
not universal variable names or guarantees that every field is safely writable.
An optional DELTARUNE adapter can add friendly names/presets from the existing cheat
trainer; the generic inspector must not depend on that adapter.

## Feature tiers

| Tier | Goal | Must work without |
|---|---|---|
| A | Browse/read runtime globals and instance fields | Asset/code replacement or source files |
| B | Explicit typed scalar edits and conditional undo | GML compilation, VM bytecode swapping |
| C | Bounded array/struct inspection and verified element edits | Replacing entire scripts |
| D | Optional watch/freeze controls with explicit opt-in | Any asset reload support |
| E | Live asset and code replacement, each its own capability | Nothing inferred from tiers A-D |

VM and YYC are separate test targets. YYC does not inherently prevent editing
runtime-exposed variables, but discovery/writes must be proven on that build.
Native-only fields, optimized-away locals, pointers, functions, and opaque handles
remain read-only/unsupported unless a specific adapter safely exposes them.

## Available foundations and evidence

- The current connector has a generic object-call callback, reentrancy guard,
  bounded local transport, and fresh room/event snapshots verified in DELTARUNE's
  chapter-select launcher and Chapter 3. A read-only v2 endpoint now enumerates
  globals/instances and reads typed selected-instance fields. There is no setter.
- `modloader/yytk_probe/source/ModuleMain.cpp` exercises `GetGlobalInstance`,
  `variable_instance_get_names`, `EnumInstanceMembers`, `instance_find`,
  `GetInstanceObject`, and `GetBuiltin`. Existing Dwarf probe logs report successful
  reads on a YYC runner. Those tests did **not** establish safe write behavior.
- `external/YYToolkit/.../Shared/YYTK_Shared_Interface.hpp` declares
  `GetBuiltin`, `SetBuiltin`, `GetArraySize`, and `GetArrayEntry`.
- Built-in instance properties such as x/y are not ordinary dynamic members:
  the current fork rejects them through `GetInstanceMember`. Resolve their metadata
  and setter through the built-in interface instead.
- `EnumInstanceMembers` returns `AURIE_SUCCESS` for a full traversal, an empty
  instance and an early stop on the pinned fork (YYToolkit ROADMAP 22); any other
  status is an error. Pre-fix builds returned `AURIE_OBJECT_NOT_FOUND` after a full
  traversal, the same status as a failed lookup, so the sampler rejects it; on a build older
  than 5.1 (no `ENUM_MEMBERS_SUCCESS_STATUS` feature, ROADMAP 25) it reports "YYToolkit too old".

## Implementation boundaries

### 1. Read-only discovery first

Enumerate/paginate a bounded set of instance IDs and variable names on the runner
thread. Prefer supported APIs and verified builtins over native linked-list offsets.
Resolve selected instances again for every operation. Copy typed values into plain
transport data; never send native pointers or retain RValue pointers in the client.

Initially support finite numbers, exact integers, booleans, strings, null/undefined
(read-only), and summaries for containers. Represent int64 as tagged decimal text,
not a JavaScript Number that may lose precision. Bound string length, page size,
container depth, and per-frame work; detect cycles and shared references.

### 2. Versioned command channel, separate from telemetry v1

Do not silently add writes to the existing connect-and-read protocol. Introduce a
new protocol/capability set with operations such as listInstances, listGlobals,
readMembers, readValue, and writeValue. These are proposed operations, not current
APIs. Keep inspectGlobals, inspectInstances, writeScalars, writeBuiltins,
writeArrayElements, liveAssets, and liveCode independent and default-off.

For mutation require explicit editor authorization, a verified local peer process,
a process/session nonce, request ID, selected target token, expected type/value
revision, and a typed replacement value. A pipe name/PID from an untrusted JSON
message is not authentication. Verify server process identity using an OS-backed
mechanism before enabling writes. Do not load arbitrary commands/adapters from mods.

A pipe worker validates and queues bounded messages; only the verified runner-thread
callback touches engine values. Deduplicate requests. Check expiry/session again
when dequeuing. A transport timeout after dispatch is an **unknown outcome**, not
proof no write occurred: reconcile via request status/readback rather than replaying
blindly. Reconnect never auto-reapplies mutations.

### 3. Safe scalar application

Before each write:

1. Verify connected build, capabilities, mutation authorization, and session.
2. Re-resolve the global/member/instance token and validate lifetime. Reject stale
   room/instance generations and reused IDs; if liveness cannot be proved, refuse.
3. Read the present value. Require an expected-value/type match or make the user
   refresh; never overwrite a value that changed unnoticed.
4. Validate parsing/range/writable metadata. Do not coerce a reference into a number.
5. Use the runner/YYToolkit setter with proper RValue ownership. Candidate dynamic
   routes are `variable_global_set` / `variable_instance_set`; confirm semantics
   with the pinned API and live tests before enabling them. Builtins use their
   verified setter; a missing setter stays read-only.
6. Read back immediately on the same runner-thread turn and report the actual value
   and any clamp/failure. A later refresh may show the game overwrote it again.

Do not expose structural builtin changes such as room transitions as ordinary
scalar writes. Begin with a narrow tested set, expanding only after verification.
No arbitrary expression evaluator, C++ call endpoint, raw memory editor, or blanket
'make writable' fallback in the first release.

### 4. Arrays, watches, and undo

Array/struct editors must resolve the path again, check type and bounds at each
step, and use the engine's ownership/copy-on-write semantics. No UI address arithmetic
or cached element pointer. Add container writes only after scalar tests pass.

Undo submits another guarded operation and only succeeds if the target still exists
and its current value matches the earlier readback. It cannot undo a sound, spawned
object, quest transition, or save triggered by the game. Multi-field atomic undo is
not promised.

Watch is read-only by default. A later Freeze feature requires separate opt-in,
per-frame budgets and clear indication that values are being reapplied. Disconnect,
room/session changes, or lost ownership must stop freezes; no auto-resume.

Runtime editing does not directly patch disk files. The game may autosave edited
state, so warn before enabling writes and recommend a save backup. Restarting the
game is not a guaranteed rollback of persistent consequences.

## Acceptance gates

- [ ] Read-only instance/global search and typed values work in DELTARUNE and in
  Dwarf Eats Mountain; report results separately, not inferred from injection.
- [ ] A dedicated disposable test variable can be read, edited, read back, and
  restored in each game without touching the user's save progress.
- [ ] Numeric/boolean/string behavior is verified separately; preserve int64 exactly.
- [ ] Known builtins are routed through their builtin setter, not dynamic members.
- [ ] Invalid type, read-only field, stale revision, destroyed/reused instance,
  room transition, process restart, and unsupported runner all refuse writes.
- [ ] Malformed/oversized requests, unauthorized connection, timeout, duplicate
  request, and cancellation paths are covered by automated transport tests.
- [ ] Array bounds/cycles/ownership tests pass before container editing is enabled.
- [ ] Undo conflicts are visible; pending UI edits survive background refresh.
- [ ] End-to-end UI tests and live-game readback prove application. Synthetic
  transport tests alone do not satisfy live-edit acceptance.
- [ ] With liveAssets and liveCode both false, tiers A/B remain usable.

**Next implementation milestone:** Tier C bounded array/struct inspection and verified element
edits. Tier B is complete: explicit scalar edits have verified readback, mutation authorization,
lifetime guards and conditional undo on VM and YYC. Do not block Tier C on full live asset
replacement, GMEdit integration, or a room designer.

## Tier B verification

Completed (ROADMAP 13). What the scalar-write path decided, so verification checks the
same thing:

- **Types:** `real` (finite), `int32`, `int64` (exact decimal), `bool`, `string` (UTF-8,
  at most 511 bytes). A write keeps the field's current type. Everything else is read-only.
- **Targets:** global variables, instance dynamic variables, and these instance builtins
  through `SetBuiltin`: `x y depth visible image_index image_speed image_xscale image_yscale
  image_angle image_alpha image_blend speed direction hspeed vspeed`. Global builtins and
  `id object_index persistent sprite_index` are read-only.
- **Guards:** session nonce, request-ID dedupe, same room, target re-resolved (instance `id`
  and object name), expected type and value, strict parse, readback on the same turn.
- **Identity:** the pipe is user-only with remote clients rejected and
  `FILE_FLAG_FIRST_PIPE_INSTANCE`; on Linux the relay needs the registry token, entries are
  scoped per Wine prefix, and an entry is listed only after an authenticated relay ping
  (ROADMAP 65; the registry's Unix PID/start time are wineserver's). The editor does not yet call
  `GetNamedPipeServerProcessId` on Windows (Node has no binding).
  TODO: add it if a native helper becomes available.

Synthetic (both backends share them): `editor/runtime/build.sh test` (or `build.bat test`),
`node --test editor/runtime/tests/native-interop.cjs`, `npm test` and `npm run test:ui` in
`editor/`. These prove grammar, guards and UI handling, **not** live application.

### How to test on a live game (record results per backend)

1. Build `editor/runtime` and back up the installed `RunnerEditor.dll`, then install the new
   one into the game's mods folder (DELTARUNE: VM; Dwarf Eats Mountain: YYC). Launch the game.
2. Telemetry must show `runnerType` `vm` or `yyc` and `writeScalars:true`.
3. In Runner Studio, Connect, open Runtime Explorer, then **Enable writes…** and confirm.
   The badge shows `Writes enabled · VM` (or `· YYC`).
4. For each type, pick a disposable or visible field (a global flag, a player `x`, a
   string). Edit it, press Enter, and check that the cell shows the readback. **Refresh
   fields** must show the new value, and the game must act on it (for example, the player
   moves for `x`). Use **Undo** to restore it.
5. Edge cases: invalid text (refused in the editor), a value the game changes every frame
   (stale), an instance destroyed after selection (target), a write after a room change
   (room), rapid successive Enter presses (one write per request ID), a reconnect (writes
   must be enabled again).
6. Restore the backed-up DLL and compare installs against the backups.

The scripts and fixture mod used for the VM run are in `editor/tests/live/` (see its README).

| Backend | Status | Card |
|---|---|---|
| VM (DELTARUNE) | **live-verified 2026-12-15**, all in-scope cases pass (checklist below) | t_30fbe37e |
| YYC (Dwarf Eats Mountain) | **live-verified 2026-12-15**: all in-scope cases pass except int32 (no int32 field exists in this game); one fix (float32 builtin readback) | t_a7e203cc |
| VM, combined with the Scripts panel | **live-verified 2026-12-17** (ROADMAP 64, below); a YYC combined session is ROADMAP 67 | t_6c973dc4 |

### YYC results: Dwarf Eats Mountain 1.1.0 (t_a7e203cc)

Setup: runner 2024.14.4.268 (YYC) under Wine 11.23, default prefix; current loader
`version.dll`; fork `YYToolkit.dll` built from `d83ab0e` (`tools/build_yytoolkit.sh`) and
`RunnerEditor.dll` from this tree in `mods/aurie`. The installed `mods/` and `version.dll` were
backed up first and restored afterwards (checksums matched). Telemetry: `runnerType:"yyc"`,
`writeScalars:true`, `writeBuiltins:true`. Room `rGame`. Every write reported backend
`yyc/gml-variable`. Values were driven through `editor/lib/runtime.cjs` (the code the editor's
main process uses) and through the Runner Studio UI (Playwright against the real Electron app).

**Game sees the writes.** The compiled game code read every written value on its next step.
No cached or inlined copies showed up:

- `oSys.gold` (instance real) 777 → 123456.5. The game's own income tracking then reported
  `goldTotalIncome` 122679.5 (exactly the difference) and copied it into `gpm_gold_prev`.
- `oSys.mountainHealth` → 0. The game killed the mountain: `oWords` popups spawned,
  `mountainLevel` became 2, and the game generated a new `mountainName`.
- `oKhazadGreathold.x` (builtin) 25 → 40 stayed put, and the runner's `xprevious` followed it
  the next frame.

| Case | Target | Result |
|---|---|---|
| real | instance dynamic `oSys.gold`, global `sparkle_budget_cap` (61.25) | applied, readback matches, persists |
| bool | instance `oGUI.hb_show_numbers`, global `supporter_pack_force_unlocked` | applied, persists |
| string (UTF-8) | instance `oSys.mountainName` = `YYC Test ✓ é`, global `fntTagDebug` | applied, exact bytes read back |
| int64 | instance `UI.__logMessageLevel` = 9007199254740993 (2^53+1) | applied, exact |
| int32 | — | **not testable**: no int32 global or member exists in this game (2,519 globals and 6 instances scanned). Covered only by the synthetic tests |
| builtins | `x y depth visible image_index image_speed image_xscale image_yscale image_angle image_alpha image_blend speed direction hspeed vspeed` on `oMountain`/`oKhazadGreathold`/`oGround` | all applied. The runner's setter keeps coupled values consistent: `hspeed=2` after `direction=90` gave `speed=2, direction=0` |
| game overwrite | `oMountain.x/y/image_angle` | applied, then the game resets them every step from `originalX`/`visualOffsetX`. A later refresh shows the game's value. This is game logic, as the plan expects |
| read-only builtins | `persistent`, `image_number`, `bbox_left`, `xprevious`, `gravity`, `friction` | `readOnly`. On this runner `id`, `object_index`, `sprite_index` and `room` read as `reference`, which has no write grammar (the connection closes without a reply) |
| non-scalars | arrays, structs, references, unset | marked read-only in pages. A raw write is refused (`stale`, or no reply for `array`) |

Edge cases (the raw lines bypass the editor and hit the native guards directly):

- **Invalid input:** the editor refuses `abc`, `NaN`, `Infinity`, `1e999`, an empty string,
  ` 5`, int64 2^63 and `1.5`, bool `yes`, a 512-byte string, array types, and a global with
  `builtin` source, all before sending. Sent raw, the runner returns `type` for `abc`, `nan`,
  `0x10`, int64 overflow and bool `2`.
- **Type mismatch** (e.g. a bool field written as `real`, a real as `string`/`int64`): the runner
  returns `stale`, because the expected type no longer matches the field. Nothing is written.
- **Stale:** a wrong expected value, and the ticking `oGUI.gameTimer`, return `stale`. The
  animating `oMountain.image_index` was refused as stale during a normal restore.
- **Lifetime:** an unknown ID (199999) returns `target`. An `oWords` instance (100009) destroyed
  by the game after it was listed returns `target` for both builtin and dynamic writes. A wrong
  object name returns `target`. A missing dynamic variable returns `target` and is **not**
  created. A builtin name sent through the dynamic route returns `target`.
- **Room / session:** a wrong room returns `room`. After the game restarted, Wine gave the new
  process the **same Windows PID (32)**, and the old nonce was refused with `session`.
- **Duplicate / rapid:** resending a request ID replays the first result (`duplicate:true`) and
  never writes twice. A value written in between survived. 20 concurrent writes with the same
  expected value gave 1 applied, 11 `stale` and 8 busy-reconciled-to-`notDelivered`. 30
  sequential writes took ~600 ms, all applied. In the UI, three rapid Enter presses produced one
  write.
- **UI (Runner Studio, real Electron, YYC game):** Read-only until **Enable writes…**; the badge
  reads `Writes enabled · YYC`. Global and instance edits show the readback; **Refresh fields**
  shows the new value; conditional **Undo** restores it; invalid text gets `aria-invalid`;
  builtin `id` is not editable. After a disconnect and reconnect the editor is read-only again.

**Fixed (YYC run, applies to both backends):** builtin reals are float32 in `CInstance`, so
`image_alpha = 0.9` read back `0.8999999761581421`, and the write was reported as "applied
(readback differs)" as if the game had clamped it. `ScalarWriter` now counts a builtin
readback equal to the float32-narrowed request as a match, and `after` still shows the exact
stored value. A real clamp still reports `readback`. Synthetic test in `tests/scalar-write.cpp`;
re-verified live (`0.9`, `1.1`, `30.3`, `12.34` all `matches:true`).

**Open, not a write-path defect:** in this game, nonzero `hspeed`/`speed` never moved an
instance, on any of six objects. The setter accepted the value and recomputed the coupled
fields, and the runner stepped the instances (`xprevious` tracked `x`). The writes use the
runner's own builtin setter, the same one compiled GML assignment uses, so the cause is
probably DEM or the 2024.14 runner's motion handling, not the write route. It was not
investigated further.

**Testing hazard:** DEM autosaves every 5 minutes (`oSys.autosaveEnabled`). One autosave caught
the test values, which were then repaired by hand in `savegame.json`. Before testing writes on
a game, back up its save and turn off autosave (on DEM: write `oSys.autosaveEnabled=false`
first). Killing the prefix (`wineserver -k`) skips the save-on-exit.

### VM results: DELTARUNE Chapter 2 (t_30fbe37e)

Setup: DELTARUNE v23 (Steam) under Proton, launched without the Steam client; `RunnerEditor.dll` from this tree
(including the float32 fix above) in `mods/aurie`. The fixture mod `editor/tests/live/TierBTest`
was installed for the run. Telemetry: `runnerType:"vm"`, `writeScalars:true`,
`writeBuiltins:true`. Room `room_dw_city_hacker`. Every write reported backend
`vm/gml-variable`. Values were driven through `editor/lib/runtime.cjs` (`editor/tests/live/*.cjs`)
and through the Runner Studio UI (`editor/tests/live/ui.cjs`, real Electron). The installed DLL
was restored afterwards (sha256 matched) and the fixture removed. Nothing was saved in-game.

**Game sees the writes.** "GML observes" means the fixture's `obj_time` step code read the value
with the written type (`typeof` + `string`) on the next step and drew it on screen.

- [x] **real**: global `tierb_real` 1.5 → -273.25, and instance `obj_marker.tierb_val`. GML observes.
  `obj_mainchara.bwspeed` 4 → 12 made Kris walk 164 px in 0.5 s, and he walked into the next
  NPC trigger.
- [x] **int32**: global `tierb_i32` → -2147483648, and instance `obj_marker.tierb_i32` → 2147483647.
  Both stay `int32` and GML observes them. The VM has no int32 cast: `buffer_peek(buffer_s32)`
  is the only source found. Literals, `ord`, bit operations, `irandom` and similar give `real`.
- [x] **int64**: global → 9007199254740993 (2^53+1) and instance → INT64_MAX, both exact.
  `obj_savepoint.mydialoguer` (an int64 game value) → INT64_MIN and back.
- [x] **bool**: global `tierb_bool`, instance `obj_marker.tierb_bool` and `obj_ch2_city01.noellejoin`.
  GML observes `bool`.
- [x] **string**: UTF-8 with quotes and `%` (`héllo wörld ☃ "q" %20`), a 511-byte string, and
  instance `obj_caterpillarchara.name`. Exact bytes read back and GML observes them.
- [x] **builtins** on `obj_mainchara`: all 15 applied with a matching readback.
  - Visible effects in screenshots: `x`/`y` (the camera follows Kris); `image_xscale 4`,
    `image_angle 45`, `image_alpha 0.5` and `image_blend 255` (a red, rotated, stretched,
    half-transparent Kris); `visible 0` (Kris hidden).
  - Motion: `hspeed 3` moved x 525→564, `vspeed -2` moved y, and `speed`/`direction` moved him
    along the direction. The coupled fields were recomputed. On VM, motion builtins do move the
    instance, unlike the YYC "Open" note above.
  - The game overwrites `depth` every step (from y), and `image_index` advanced by
    `image_speed`. Later refreshes show the game's values, as the plan expects.
  - Builtin reals are float32 on VM too: `image_alpha 0.9` → 0.8999999761581421 and `x 361.1` →
    361.1000061035156. Both are `matches:true` with the fix above; dynamic reals stay doubles.
- [x] **Undo**: every write was restored with a conditional write (expected = readback). The
  UI's Undo restored five globals and Kris's `x`.

Edge cases:

- [x] **Invalid input:** the editor refuses `abc`, `NaN`, `1e999`, int32 2^31 and `1.5`, int64
  2^63, bool `1`, and a 512-byte string, all before sending. In the UI the input stays open.
  Sent raw, the runner returns `type` for `abc`, int32 overflow and bool `yes`. Malformed
  lines, unknown ops and a builtin on a global get no reply (the connection closes).
- [x] **Type mismatch:** a real sent as int32, an int32 as real, a string as bool and a
  reference as real all return `stale`. Nothing is written.
- [x] **Stale:** the per-step counter `tierb_hits` returns `stale`.
- [x] **Lifetime:** unknown ID 99999 → `target`. A live ID with the wrong object name →
  `target`. The fixture marker selected and then destroyed by the game (a Tier B write set
  `tierb_kill`) → `target` for both dynamic and builtin writes. A missing dynamic variable →
  `target`, and it is not created. `sprite_index` → `readOnly`.
- [x] **Room:** a real transition (`room_dw_city_roadblock` → `room_dw_city_hacker` by walking
  through the door) → `room` for globals and the old Kris. The old Kris ID with the new room
  name → `target` (the new room's Kris has another ID).
- [x] **Session:** a wrong nonce → `session`. Reconnecting in the UI returns to read-only with
  0 editable cells.
- [x] **Duplicate / rapid:** five parallel sends with one request ID produced one write; the
  other four, and a later resend, return `duplicate:true`. `status` replays the result, and an
  unknown ID returns `notFound`. Eight parallel writes with the same expected value: 1 applied,
  7 `stale`. A 50-write sequential chain: 50/50 applied in ~1.7 s, and GML observed the final
  value.

**Fixed during the VM run (not VM-specific):**

- Runner Studio layout: with five or more history entries, the explorer squeezed the field
  table to one row, and the history slid under the explorer footer, which then caught the
  clicks on the lower Undo buttons. `#runtime-content` now has a min-content height (the
  explorer scrolls instead), and the field and object lists use a `0px` flex basis with a
  160 px / 40 px minimum. Regression assertion in `tests/writes.e2e.cjs`.
- Registry hazard: `build.sh test` ran the relay tests in the default Wine prefix against the
  shared `~/.cache/runner-studio`. Wine PIDs repeat across prefixes (see the YYC note above), so
  the tests could delete a running game's `RunnerEditor-<pid>.json`. During this run the live
  game's entry disappeared, and that is the likely cause. The tests now use a private
  `RUNNER_STUDIO_RUNTIME_DIR`. `TcpRelay::Stop` deletes the entry only while it still holds its
  own token (test in `inspector-transport.cpp`).

**Follow-ups found here (not write-path defects), both fixed by ROADMAP 65 (`f84c853`):**

- The registry `unixPid` is the **wineserver's** PID, not the game's (Wine evidently serves the
  `/proc/self/stat` open from wineserver). So a process that exits while its prefix lives on keeps
  a "live" entry. After DELTARUNE's chapter switch, the launcher's entry still shows up in
  Connect and times out. Two games in different prefixes with the same Wine PID still share one
  registry file name.
- While writes are enabled, the Runtime panel still says "Mode: Read-only inspection" and the
  workspace header says "Runtime · read-only".

## Tier E: live GML replacement (ROADMAP 16)

`RunnerLive-<pid>` is a separate, user-only pipe and relay channel (grammar:
`runtime/README.md`, "Live code channel"). Its own per-process nonce is handed out by `session`,
and Runner Studio asks for it only after explicit authorization (one dialog per connection) and
only while the bridge reports `liveCode:true`, which requires a runner able to link code and a
ready in-game compiler. It accepts only an existing script or `gml_*` code-entry target plus a
GML body of at most 64 KiB; there is no arbitrary native/eval endpoint. Apply compiles through
the shared `GmlRuntime`, then calls `ApplyLive`; Revert calls `RevertLive`, and only for IDs this
session applied.

Rules:

- **Nothing on disk.** Apply live sends the editor buffer; Save stays separate in both directions.
- **What a buffer becomes** (`ui/live-source.js`): an object event file is the event's body; each
  top-level `function` of a 2.3 script becomes the body of `gml_Script_<name>` (parameters bound
  from `argument[i]`, line numbers kept); fragments, patches, constructors and other top-level
  statements are refused before anything is sent.
- **Revert.** Revert live undoes the active buffer's replacements. Applying a buffer again replaces
  its previous replacement (new one first, then the old one is reverted).
- **Disconnect reverts; reconnect never re-applies.** Disconnect sends `release`. A connection
  loss, a killed Studio or a dead relay is covered by the lease: without a heartbeat (sent once a
  second) for five seconds of game-thread time the game reverts everything that session applied.
  Game-thread stalls (a load hitch, the compile itself) are not counted against the editor, and
  the editor tolerates single late heartbeat replies within the lease.
- **Unknown outcomes.** A lost or late reply is reconciled with `status <request id>`; a request
  is never re-sent. `notFound` means it never reached the game thread. If the status is unknown
  too, Output says so and tells the user that disconnecting restores the original code.
- **Compile errors** come back as Underanalyzer's text (cut to 3000 bytes); Output shows the line
  and the editor marks it.
- `liveAssets` remains false (separate card t_d740db12).

### Decompile live code (ROADMAP 68, t_2d58092d)

A read-only `decompile <nonce> <request> =<script or gml_* name>` on the same channel and session
(the first decompile asks for the live-code session with its own dialog; it does not count as
the Apply live confirmation). VM only: on YYC the bridge answers `unsupported` and the Scripts tab
shows why, without changing any capability. Replies are never remembered for `status` (they can
be 256 KiB and repeating one is harmless). The editor opens the GML in a transient buffer labelled
**Decompiled live VM code**; Apply live/Revert live work on it as on any event or script buffer,
Save writes only over a matching loose file after confirmation, and code applied by this editor
offers the retained text instead of decompiling. Architecture and name provenance:
[`ARCHITECTURE.md`](ARCHITECTURE.md#live-vm-decompilation-roadmap-68).

Verification so far is synthetic (unlink round trip and malformed buffers, decompile → recompile
equivalence, protocol and UI tests). **Live check pending** (acceptance item 6): on DELTARUNE,
decompile a vanilla script, a loose-GML replacement and a Runner Studio live replacement; edit a
harmless statement, Apply live, observe it, Revert, confirm the original behaviour; on Dwarf Eats
Mountain confirm the unsupported message. Back up the install first and restore + diff it
afterwards, as for Tier E.

### Tier E verification (2026-12-19, t_fbc59e3f)

`editor/tests/live/apply-live.cjs` drives the real Runner Studio UI against a running game: a
syntax error (Output names line 2, editor annotation), Apply live of an edited event (the edit
bumps a global counter and draws a visible marker), Apply live of a 2.3 script file whose
function has a defaulted parameter, Revert live, Apply + Disconnect (auto-revert), reconnect
(nothing re-applied), and Apply + killing Studio (lease expiry). The workspace file was unchanged
afterwards. Both installs were backed up, restored and md5-diffed (identical).

| Runner | Targets | Result |
|---|---|---|
| DELTARUNE launcher, VM, Proton | `gml_Object_obj_ui_version_Draw_0` (version text drawn lime with a marker, edited from the launcher's own code), `gml_Script_get_version` | pass: counter 1→39 while applied, frozen after Revert, Disconnect and reconnect; the script returned `LIVE:dflt:0`; lease revert after 6.7 s; screenshots show the edited and the original text |
| Dwarf Eats Mountain, YYC, Wine 11.23 | `gml_Object_oGUI_Draw_64` (YYC has no source: the buffer replaces the compiled event, hiding part of the HUD and drawing a marker), `gml_Script_loc` | pass: counter 34→146 while applied, frozen afterwards; the script returned `LIVE:probe:dflt:1`; lease revert after 7.6 s; screenshots show the replaced and the restored HUD |

Found and fixed during the YYC run:

- `gm::Replace` of a script failed with `AURIE_INSUFFICIENT_MEMORY`: Scripts-panel call counting
  had taken all 64 YYC detour slots. The pool is now 128 and counting takes at most 64
  (`MaxYycCounted` in `script_hooks.hpp`).
- RunnerEditor's init hung in about one launch in three on Dwarf Eats Mountain: it created the
  YYC call-counting detours in `ModuleInitialize` while the game's main thread already ran, and
  Aurie froze that thread inside a heap allocation (winedbg backtraces). Call counting and the CLR
  start now run in the first game-thread callback; afterwards 12/12 launches initialized and 8/8
  more had advancing events and `liveCode:true`.

## Combined Scripts + Tier B session (ROADMAP 64)

**Pass, 2026-12-17 (`t_6c973dc4`):** DELTARUNE Chapter 2 under Proton (VM) ran the post-task-15
`RunnerEditor.dll` with the disposable `TierBTest` fixture. In one real Runner Studio/Electron
connection, the tester enabled writes and changed `global.tierb_real` from `1.5` to `3.25`; the
runner returned `global.tierb_real = 3.25 (read back)`. Conditional Undo returned it to `1.5`,
which a fresh inspector read confirmed. Without disconnecting, the **Scripts** tab showed 48
counted rows: `gml_Script___view_get` had 54,094 calls (other observed rows included `i_ex`,
`scr_debug`, `button1_p`, and `scr_is_switch_os`). VM has no native address in this snapshot,
so those cells correctly showed `—`.

Afterward, the game was stopped, `mods/TierBTest` was removed, and `mods/aurie/RunnerEditor.dll`
was restored byte-for-byte to SHA-256
`f65dc244246e8b84c336a45e74d653a00022ab7a81fe38c5d94d4b5076e01232`. The durable original-DLL
backup is outside the repository at `/mnt/steamdrive/DeltaRune-backups/2026-12-17-task64-combined-smoke/`.
