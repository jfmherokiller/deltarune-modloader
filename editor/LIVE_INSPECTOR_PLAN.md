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
synthetic native, transport, interop and UI tests; live VM and YYC verification is
tracked below. Nested expansion, watches and freezes remain plan, not shipped support.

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
- Returning `AURIE_OBJECT_NOT_FOUND` after a full enumeration can mean no callback
  requested early termination; distinguish this from an empty enumeration by
  following the documented callback contract, not by flattening all statuses.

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

**Next implementation milestone:** one explicit scalar edit with verified readback,
mutation authorization, lifetime guards and conditional undo. Read-only browsing is
implemented; Dwarf live acceptance and nested expansion remain open. Do not block this
on full live asset replacement, GMEdit integration, or a room designer.

## Tier B verification

Implemented (ROADMAP 13). What the scalar-write path decided, so verification checks the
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
  `FILE_FLAG_FIRST_PIPE_INSTANCE`; on Linux the relay needs the registry token, and the
  registry's Unix PID and start time are checked. The editor does not yet call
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

| Backend | Status | Card |
|---|---|---|
| VM (DELTARUNE) | not yet live-verified | t_30fbe37e |
| YYC (Dwarf Eats Mountain) | **live-verified 2026-12-15**: all in-scope cases pass except int32 (no int32 field exists in this game); one fix (float32 builtin readback) | t_a7e203cc |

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
