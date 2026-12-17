# Research: running UNDERTALE inside DELTARUNE via the Chapter 3 board system

Card t_d3e0b33f. Research only — nothing below was built, no game was launched, and no
UNDERTALE asset or line of its code is reproduced here or cached anywhere. This is a feasibility
and planning document.

## tl;dr

- The Chapter 3 "board" system (the in-story TV game show) is **not** a sandboxed engine for
  running foreign content. It is ordinary DELTARUNE rooms and objects, wrapped by a camera crop
  and a CRT post-process shader so the output looks like a TV picture, plus a bespoke 32px
  tile/pathfinding grid for the board minigames themselves. It gives a *visual skin*, not an
  execution sandbox. Building "on" it buys nothing for running someone else's game logic.
- Of the card's three approaches, (c) as literally stated — running UNDERTALE's bytecode 16
  through this project's runtime-GML linker inside the Chapter 3 (bytecode 17, x64) runner — is
  not practical. Bytecode from one GameMaker runner build cannot be executed by another: the
  opcode table, operand encoding, RValue/array layout (32-bit 2D copy-on-write vs 64-bit 1D),
  instance/variable addressing and built-in call IDs are all specific to the runner that compiled
  that bytecode. There is no "remap names and run it" bridge at the bytecode level. The only
  working route into DELTARUNE's own VM is **source**: GML text, recompiled by DELTARUNE's own
  toolchain. That collapses (c) into (a) once you look at what `gmlo_link.hpp`/LooseModCompiler
  actually do (link/compile GML text against the current process's own VM; they do not execute
  another runner's bytecode).
- A **full transplant** of UNDERTALE (approach a, done completely) is a large effort — porting
  roughly a thousand objects, hundreds of rooms, and an entire battle engine across two GameMaker
  generations, catching every built-in/array/text-system difference along the way. That is
  realistically a multi-month solo effort and **not recommended** as a project.
- A **small vertical-slice recreation** (approach b: one room + basic walk, maybe one battle
  skeleton, built fresh against this project's existing loose-mod tooling, reading the user's own
  UNDERTALE assets at runtime) is realistic and matches the proof-of-concept the card itself asks
  for. **Recommendation: do the small PoC if this is wanted as a fun one-off homage; do not pursue
  a full UNDERTALE-in-DELTARUNE port.** The board/TV framing is worth reusing only as a cosmetic
  skin for such a PoC (it is a nice fit for a "watching UNDERTALE on Chapter 3's TV" joke), never
  as a technical shortcut.

## 1. What the Chapter 3 board system actually gives us

Read from the decompiled GML at `RE/code/chapter3/` (engine files, not the ~850 per-board-minigame
object files that implement individual TV games like the sword duel, the boat chase, etc.):

- **`obj_board_controller`** (one per board room) holds board-wide state: turn number, menu state,
  a palette-swap handle, and — relevant here — a **32px tile grid** built with GameMaker's
  `mp_grid_create`/`mp_grid_add_cell` from every `obj_board_solid`/`obj_board_blockpath` instance
  in the room (`Step_0`). This is a conventional 2D tile-based movement/pathfinding grid, nothing
  UNDERTALE-specific or reusable as a generic "run another game" interpreter.
- **The "TV screen" look is a post-process, not a separate render target for foreign content.**
  `obj_board_controller:Draw_0` crops a fixed rectangle out of `application_surface` (the normal
  game frame; default 384×256 at offset 128,64, sized per room/scene), optionally desaturates it
  with a grayscale shader or palette swap, then runs it through `shd_crt` (vignette, chromatic
  aberration, scanline wobble) and draws the result back over the original area. The "TV" is a
  shader on the existing scene, not a child process or virtual console.
- **`obj_board_screen` / `obj_board_camera` / `obj_board_playercamera`** manage room-local camera
  framing and transitions for the board minigames; **`obj_round_evaluation`** reads
  `global.flag[1117]` ("board points", confirmed against `mods_examples/CheatMenu/RESEARCH.md`'s
  currency table) into `totalpoints` at the end of a round and resets it — ordinary scorekeeping,
  not an engine boundary.
- Everything else under the `obj_board_*` prefix (`_solid`, `_pickup`, `_treasure`, `_bomb`,
  `_watertile`, `_npc`, `_writer`, …) is minigame content: generic tile/物 building blocks reused
  across the ~10 individual TV-show boards (sword duel, boat chase, quiz, etc.), each of which also
  has its own large block of bespoke objects (`obj_board_1_sword_*`, `obj_board_b2_*`, …).

**Conclusion for Q1:** nothing here is a "console that runs another game's rooms." It is DELTARUNE's
normal object/room system, authored per-board like every other part of the game, with a shared
camera-crop + CRT shader for presentation. The only genuinely reusable piece for a UNDERTALE-themed
PoC is that shader+crop trick, as a skin.

## 2. The three approaches

### (a) Asset/code transplant (UndertaleModLib + LooseModCompiler)

This project already vendors `external/UndertaleModTool` (UndertaleModLib/UndertaleModCli) and
builds `compiler/LooseModCompiler` on top of it; `RE/13_undertale_runner.md` already confirms
UndertaleModLib fully supports UNDERTALE's bytecode-16 `data.win`. So the *tooling* to read
UNDERTALE's rooms/objects/sprites/GML offline already exists and needs no new work to open the
file.

What transplant would actually involve:
- Decompile UNDERTALE's objects/rooms/scripts (offline, via UndertaleModLib) and recompile that
  GML source through DELTARUNE's own LooseModCompiler/runtime pipeline — not execute UNDERTALE's
  own compiled bytecode.
- Fix every GMS-1.4-vs-2022+ incompatibility along the way. **This section was re-checked against
  a real dump of the user's own `data.win`** (6,272 code entries, 63,977 strings; confirmed
  bytecode 16, GMS1.4, not YYC — matches `RE/13` exactly), not just the structural docs:
  - `background_*` and `view_*` legacy built-ins are genuinely used (19 and 170 code entries
    respectively) and DELTARUNE's own compatibility shims
    (`RE/code/chapter3/gml_GlobalScript___background_*`, `___view_*`) likely cover these calls
    unchanged, as expected.
  - **Correction:** `d3d_*` was wrongly listed here as an example of a legacy call UNDERTALE makes
    that DELTARUNE already shims (`d3d_set_fog`). A full-text search of all 6,272 real code
    entries and the full string table found **zero** `d3d_*` calls anywhere in UNDERTALE's code.
    UNDERTALE does not use the `d3d_*` API at all; this is a non-issue, not something needing a
    shim.
  - The text/typewriter system concern is confirmed real and concrete: UNDERTALE's main writer
    object is literally named `OBJ_WRITER` (verified: `gml_Object_OBJ_WRITER_Create_0.gml` exists
    and calls `script_execute(SCR_TEXT, global.msc)`), not `obj_base_writer` or any
    DELTARUNE-style name — confirming the naming/API mismatch with DELTARUNE's `obj_writer` is
    real and needs a shim or a rewrite, not just a rename.
  - The array-semantics concern is confirmed real with concrete evidence, not just structural
    theory: UNDERTALE's code does use comma-indexed 2D array syntax (e.g.
    `gml_Object_obj_snowfloor_Create_0.gml`: `snowx[xx, yy]`, `snowy[xx, yy]`, `dodraw[xx, yy]`),
    which relies on GMS1.4's 32-bit 2D copy-on-write array behavior that DELTARUNE's 1D arrays do
    not reproduce exactly.
  - **Correction/simplification:** "audio group handling" is moot, not an open risk. UNDERTALE's
    code contains zero `audio_group*` calls anywhere; its audio API usage is limited to the
    simple, long-standing `audio_play_sound`/`audio_stop_sound`/`audio_sound_gain`/
    `audio_sound_pitch`/`audio_is_playing` family, which has no GMS1.4-specific semantics to
    reconcile.
  - Still not checked against real GML text (ran out of scope for this pass): room/view index and
    texture-page differences, and `argument`/array semantics beyond the one confirmed 2D-array
    example above.
- Scale: UNDERTALE has on the order of a thousand objects and hundreds of rooms, plus its own
  overworld and battle engines. Checking and porting all of it is a large effort (likely low
  months of solo work), not a weekend project, even with the compiler tooling in hand.

**Effort/blockers:** Large (M→XL for a full port). Main blockers are the undiscovered subset of
GMS-1.4-only built-ins/semantics beyond what's already shimmed, and sheer object/room count, not
the compiler pipeline itself (that part is already proven to handle this bytecode version).

### (b) Recreation on top of existing loose-mod tooling

Reimplement a *slice* of UNDERTALE (one room, basic walk, optionally one battle skeleton) as new
objects written against DELTARUNE's own GML and this project's existing asset-override path
(`sprite_add`, `audio_create_stream`, already used elsewhere for loose-file mods per
`RE/12_yyc_assets_and_code.md`), reading the user's own UNDERTALE sprites/audio from their local
install at runtime rather than porting UNDERTALE's code. The board system's camera-crop+CRT-shader
trick (§1) can be reused purely as a presentation skin ("watching UNDERTALE through the TV") — that
much *is* a legitimate, low-effort win from the board research, independent of the code-transplant
question.

**Effort/blockers:** Small, for a one-room/one-mechanic vertical slice (the card's own suggested
PoC, see §5). Scales up fast if the goal becomes "recreate most of the game," at which point it is
effort-equivalent to (a) without the benefit of reusing UNDERTALE's own GML as a starting point.

### (c) "Bytecode route" via the runtime-GML linker

As framed in the card (run UNDERTALE's v16 bytecode through `gml_runtime.hpp`/`gmlo_link.hpp`
inside the Chapter 3 x64 runner, with names/strings remapped), **this is not practical, and the
card should say so honestly rather than treat it as a third option.** `gmlo_link.hpp` and
`gmlrt::Runtime::CompileAndRun` work by compiling **GML source text** and linking the result into
the *current process's own* `CCode`/`VMBuffer`/built-in table — the same mechanism used for
in-process live GML replacement on DELTARUNE itself (ROADMAP 42/46). They have never executed
*pre-compiled bytecode from a different runner build*, and doing so would require reimplementing
an x86/bytecode-16 VM (threaded handler table, 32-bit 2D copy-on-write arrays, 16-byte RValues
with different field layouts than DELTARUNE's, a completely different built-in table/ID space)
inside — or alongside — DELTARUNE's x64 process, then bridging every call back into DELTARUNE's
own instances/rooms. That is strictly harder than the GMS-1.4 32-bit *injection port* this project
already tracks as its own multi-card effort (ROADMAP 56–62, cards t_4fab24ea…t_7ee05d02, parked),
and even that finished port would only let tooling *observe/hook a running UNDERTALE.exe
process* — it still would not make UNDERTALE's bytecode runnable *inside DELTARUNE's own VM*, because
the two runners' bytecode formats, structure layouts, and built-in ID spaces are incompatible by
construction, not just by labeling.

**Verdict: not practical as framed.** The genuine "bytecode-adjacent" option is: finish the
32-bit port (unrelated card chain) so tooling can read a *running* UNDERTALE process's live state
(rooms, instance positions, etc.) instead of only its static `data.win` — useful as a data source
for approach (a) or (b), not as a way to execute its code inside DELTARUNE.

## 3. Battle system (soul / bullet box)

DELTARUNE already ships its own soul-movement/bullet-box battle engine (`obj_battlecontroller`
and the bullet-pattern object family used throughout Chapters 1–5), which is the direct mechanical
descendant of UNDERTALE's own battle system (same core idea: a soul confined to a box, dodging
bullet patterns). Porting UNDERTALE's *own* battle code object-for-object is not worth it — the
sane move for a PoC is to build one UNDERTALE-style encounter as a *reimplementation* using
DELTARUNE's existing battle engine as the base (new bullet patterns drawn with the user's own
UNDERTALE sprites, same approach as any other DELTARUNE battle mod), not a port or a shim over
UNDERTALE's bullet code.

## 4. Legal/distribution

No constraint here is specific to the board system or any approach above; it's the same rule this
project already follows for every other loose-file mod: nothing proprietary is committed or
shipped. Both viable approaches satisfy it the same way — (a)'s decompile/recompile step and (b)'s
sprite/audio extraction both happen as a **local build step or at runtime**, reading only from the
user's own install (`<steam>/steamapps/common/Undertale/`), with any cached intermediate files
kept under `mods/data/<mod_id>/` (per `docs/mod_storage.md`'s `modloader_data_dir()` convention)
and never committed. The repo would only ever contain the loader/mod *code*, never UNDERTALE's
assets or its GML text.

Nothing found here makes that harder than for any other loose-file mod.

## 5. A first proof-of-concept

The card's own suggestion is the right one and does not require solving the harder questions
above: load one UNDERTALE room's tiles plus Frisk's walk-sprite strip into a Chapter-3-styled board
screen and walk around.

Concrete steps, all consistent with the constraints above and nothing requiring code from
UNDERTALE itself:

1. **One-time local build step** (never committed): use the already-vendored UndertaleModLib to
   open the user's own `data.win` and export one simple room's tile layer and Frisk's walk
   animation frames to PNGs under `mods/data/<mod_id>/` (per `docs/mod_storage.md`). This step
   reads geometry/pixels only — no UNDERTALE GML is copied anywhere.
2. **New, hand-written GML**, not ported from UNDERTALE: a small `obj_ut_demo_player` object using
   `sprite_add()` to load the cached PNGs at runtime and basic 4-direction movement/animation code
   written fresh (sidesteps every built-in/array-semantics gap in §2a entirely, since no UNDERTALE
   source is being compiled).
3. Optionally place it in a room using the board controller's camera-crop + `shd_crt` shader purely
   for the "watching it on the Chapter 3 TV" look (§1) — cosmetic only, not load-bearing.
4. Walk around. This single-handedly tests the only genuinely open question for a vertical slice:
   whether asset extraction + the existing sprite/audio override path is enough to get UNDERTALE's
   *look* into a DELTARUNE scene. It does not test battle, GML porting, or the board grid at all,
   which is deliberate — those are separable, larger follow-ups.

This project's existing loose-file/runtime-asset tooling (`RE/12_yyc_assets_and_code.md`) already
covers steps 2–3 mechanically; nothing new needs to be built there.

## What this research skipped, and why

- **UNDERTALE's `data.win` has since been dumped and spot-checked (update).** The original pass of
  this research found no working `utmtcli` in its environment and relied only on the project's
  static-analysis docs. That gap has been closed: `external/UndertaleModTool/UndertaleModCli` was
  built from source already vendored in this repo (`dotnet build`, no network dependency beyond
  the local NuGet cache) and run read-only against the user's own install's `data.win`
  (`<steam>/steamapps/common/Undertale/data.win`; confirmed bytecode 16/GMS1.4/not-YYC, matching
  `RE/13` exactly), dumping all 6,272 code entries and the full string table to a local scratch
  cache (never committed, never inside this repo). §2a above now cites specific, grep-verified
  evidence from that dump instead of only structural theory, including one concrete correction
  (the `d3d_*` claim was wrong — UNDERTALE uses none) and one simplification (audio groups are a
  non-issue — UNDERTALE uses none). Full UNDERTALE GML text is still not read exhaustively; only
  the specific built-ins/patterns named in §2a were checked. A thorough pass would grep the dump
  for every other legacy built-in family before treating §2a's list as complete.
- **No live testing of either game.** Not needed to answer the card's questions — everything above
  is answerable from static analysis of DELTARUNE's own decompiled Chapter 3 code (already on
  disk) and the project's existing RE documentation. If the small PoC in §5 is actually built,
  running it in-game to confirm the sprite/animation looks right would be the natural next step,
  but that is future build work, not more research.
- **No git commit.** This file is left as an untracked, uncommitted addition so a human can review
  it first; per the research task's own instructions it would otherwise be committed straight to
  `main`.

## Proposed next steps (not committed as ROADMAP items; for the human to triage)

- If the small PoC (§5) sounds fun: scope it as its own card, explicitly bounded to "one room, one
  sprite, no battle, no GML port" so it cannot scope-creep into §2a's full-transplant effort.
- The data.win dump now exists (built `UndertaleModCli` from the vendored source and ran it
  locally; see the update note above). If the small PoC is pursued: finish checking §2a's
  remaining "not yet checked" items (room/view index, texture pages, full `argument`/array
  semantics beyond the one confirmed 2D-array example) against that dump before relying on them.
- Do not open a card for a full UNDERTALE port; this research's recommendation is that it is not
  worth the effort relative to the small homage PoC.
