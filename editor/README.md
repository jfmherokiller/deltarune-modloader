# Runner Studio — runtime editor foundation

Standalone desktop tooling for compatible GameMaker games. This lives alongside the
DELTARUNE loader for now, but the editor and bridge must not depend on DELTARUNE's
executable name, global variables, object names, or addresses.

## Run

Requires Node.js/npm on Windows for development.

```bat
cd editor
npm ci
npm start
```

Or double-click `start.bat` after installing dependencies. To open an existing mod:

```bat
npm start -- --workspace="C:\path\to\mods\MyMod"
```

Open the mod directory itself, not a game install or `data.win`. Root-level
`code/`, `sprites/`, and `sounds/` are the generic layout. Existing DELTARUNE
`all_chapters/` and `chapterN_windows/` folders also work. The editor does not
install or inject a loader, launch a game, or modify any `data.win`.

## First slice

- Modern GameMaker-style workspace arrangement: Inspector at left, tabbed workspace
  in the middle, Asset Browser at right, Output/Search Results below.
- GML editing with Ace, object events grouped together, syntax highlighting, undo,
  local word/resource completion, function/region outline, and quick file opening.
- PNG pixel previews with zoom; local OGG/WAV playback.
- Literal search across saved text resources.
- Save existing loose text files with conflict detection. Saves do **not** apply to
  the running game. Binary files are preview-only. Close warns about dirty buffers.
- Runtime Explorer: paged globals, instances grouped by object, typed builtin/dynamic
  fields, loaded-row filtering, manual refresh, and sample age. No mod folder needed.
- A separate YYToolkit bridge, described in `runtime/README.md`: read-only inspection, opt-in
  Tier B scalar writes, and live GML replacement (ROADMAP 16) once the runner reports
  `liveCode:true` (in-game compiler ready and code linking supported; verified on DELTARUNE's VM
  and on Dwarf Eats Mountain's YYC runner).
- **Apply live** compiles the active buffer in the game and replaces the running code; it never
  saves the buffer, and saving never applies it. It asks once per connection for authorization.
  - An object event file (`gml_Object_<obj>_<Event>_<n>.gml`) replaces that event's whole body.
  - A 2.3+ script file replaces each top-level `function name(params) { ... }` it declares as the
    body of `gml_Script_<name>`; parameters are bound from `argument[i]` (defaults when undefined).
    A script without declarations is the body of `gml_Script_<file name>`.
  - Refused before anything is sent: `.append`/`.prepend` fragments (Apply live needs the whole
    body), `.patch` files, constructors, other top-level statements (`#macro`, `enum`, globals),
    and bodies over 64 KiB.
  - Compiler errors appear in Output with their line, and the line is marked in the editor.
    Applying the same buffer again replaces the previous replacement instead of stacking.
  - **Revert live** restores the original code of the active buffer's targets. Disconnecting
    reverts everything that connection applied, a reconnect re-applies nothing, and a
    five-second heartbeat lease makes the game revert by itself if Studio or the relay dies.
  - The game thread is busy while it compiles (about a second for a first compile, less
    afterwards); a reply that is lost or late is reconciled by request status, never by applying
    again.
- **Decompile live code** (Runtime Explorer → Scripts, VM runners only; ROADMAP 68): a script row's
  **Decompile** button, or a typed code entry name (`gml_Object_obj_x_Step_0`), asks the game for
  the GML it runs *now*, decompiled in the game from the current bytecode with the runner's own
  names. It opens in a transient buffer labelled **Decompiled live VM code** (generated, not the
  original source: comments, formatting, macros and some local names cannot come back).
  - Read-only: nothing in the game changes. The first decompile asks for the live-code session.
  - The buffer is not a workspace file. **Apply live** / **Revert live** work on it as usual (only
    for the process it came from). **Save** replaces the loose file of the same name in the open
    mod, after confirmation. Without one (or with no mod open) it offers **Save to mod**: pick or
    create a mod folder, choose the data.win it is for (this process's chapter folder or
    `all_chapters`), and it writes `<mod>/<folder>/code/<entry>.gml`, asking before replacing an
    existing file. Unedited decompiled code can be saved too. Saving never touches data.win or the
    running game; LooseMods loads the file on the next start.
  - Code this editor applied in the session is offered as the source you applied instead.
  - Refused with the reason in Output: YYC games, scripts replaced by another plugin's native
    code, unreadable or malformed bytecode; open buffers stay as they were.
- Live assets, arbitrary evaluation, and debugger control remain unsupported.

This is not a full GameMaker IDE clone: no room canvas, docking/floating workspace
windows, resource creation, pixel painting, or debugger in this first slice.

## Keyboard

| Shortcut | Action |
|---|---|
| Ctrl+P | Go to resource |
| Ctrl+S | Save current loose text file |
| Ctrl+Shift+F | Search saved text files |
| Ctrl+F | Ace's search in the current buffer |
| Ctrl+Space | Local word/resource suggestions |

## GMEdit relationship

GMEdit is the coding-workflow reference, not a bundled dependency at this stage.
Its source uses Ace plus custom Haxe/GML integrations. This editor uses the
package-managed Ace build; sharing the editor engine does **not** provide GMEdit's
semantic analysis, syntax extensions, combined object documents, or plugin API.
Those need an explicit adapter/integration and tests. No GameMaker proprietary
assets or GMEdit binaries were copied.

Reference: <https://github.com/YellowAfterlife/GMEdit>, inspected at upstream HEAD
`4dbbf176990ceea16dcd9bb7668abd7a12c71753`. The source repository is MIT; its README
also mentions extra non-MIT components in prebuilt distributions. Review individual
component licenses before importing code or shipping those components.

## Live-variable fallback

The [Live Inspector plan](LIVE_INSPECTOR_PLAN.md) makes UnityExplorer-style runtime
variable browsing/editing a core track even if live asset or script replacement is
unavailable. It retains the GameMaker-style desktop UI: Globals/Instances explorer,
typed fields, explicit Apply, readback, watches, and conditional undo.

**Inspection implemented; editing not enabled.** Open **Connect**, select a process,
then **Runtime Explorer → Globals / Instances**. Use **Load more** for further pages;
filters search loaded rows only. Instance buttons open their typed fields. Refresh
resamples rather than modifying the game. Arrays/structs remain opaque summaries.

Verified live in DELTARUNE on 2026-10-09: launcher (110 globals, 8 instances), then
Chapter 3 `room_dw_green_room` (1,555 distinct globals, 76 distinct instances). Actual
Electron UI browsing loaded all globals and inspected first-page fields on 64
instances, with no renderer errors and values cleared on disconnect. Dwarf remains
unverified. The installed connector was upgraded with a backup; no data.win or
save files were written by this inspector.

**Automatic reconnection.** When the connected process stops answering (exit, a stall,
or a GameMaker `game_change` such as DELTARUNE's chapter switch, which starts a new
process), the status changes to *Reconnecting…* and values are cleared. Runner Studio
keeps asking the lost process and watches for a bridge that was not running when you
connected. It resumes the lost process or adopts exactly one new one, then logs
`Reconnected read-only to process N after X s`. If several new bridges appear it asks you
to choose. **Disconnect** stops the attempt, and it gives up after 180 s. Writes are never
carried over. Verified across 7 DELTARUNE chapter transitions on 2026-12-17
(`docs/testing/ingame-test-session.md`).
`node scripts/live-probe.cjs --out probe.jsonl` drives the real UI against a running game
and logs every state change, reconnection and live read as JSON lines.

Writes require a separately authorized command channel, lifetime/generation checks,
and separate live tests for VM and YYC games. An
in-game edit can be persisted by the game's own autosave; restart is not guaranteed
rollback.

## Game-independent architecture

See [ARCHITECTURE.md](ARCHITECTURE.md). A successful YYToolkit injection does not
imply every editing feature works on that runner. VM and YYC code replacement need
different backends. New games must never inherit DELTARUNE's pinned hook offsets.

## Tests

```bat
npm test
npm run test:ui
```

Build a portable app for the current OS (Electron, the UI, Ace and optionally the
game-side bridge):

```bash
npm ci
node scripts/package.cjs --out ../out/runner-studio --runtime-dll runtime/build/RunnerEditor.dll
```

Linux CI packages and launches this headlessly and uploads `runner-studio-linux-x64`; each
GitHub release attaches `runner-studio-windows-x64-<version>.zip` next to the mod loader.

Backend tests use temporary files; UI tests launch actual Electron windows and use
synthetic mod fixtures. Named-pipe fixtures test the protocol, **not** in-game
compatibility. Real-game checks must be reported separately. Test fixtures do not
redistribute decompiled game code.

Automated runs never need a person. Every UI test, `scripts/live-probe.cjs` and the
`tests/live/` drivers launch through `scripts/studio-automation.cjs`, which:

- passes `--test-discard-unsaved-on-close`, so closing with a dirty editor buffer drops it
  instead of showing the native *Keep editing / Discard and close* prompt (Playwright cannot
  answer a synchronous native dialog). The main process honours the switch only when an
  automation client also holds a remote-debugging port (`lib/close-guard.cjs`); a normal
  launch always prompts, with or without the switch, and the renderer never sees it;
- bounds every close to 10 s, then kills Electron and fails the test instead of hanging;
- removes the temporary `--user-data-dir` profile even when the test or the close failed
  (`settle()` runs every cleanup step).

Renderer `confirm()` prompts (close a dirty tab, open another mod, Apply live) are page
dialogs: Playwright dismisses them unless the test registers `page.once('dialog', …)`.
`tests/ui.e2e.cjs` covers both close paths: a dirty GML buffer after Apply live closes
without a prompt, and a normal launch still asks (the native dialog is stubbed in the main
process, never shown). Linux without X: `xvfb-run -a -s '-screen 0 1920x1200x24' npm run
test:ui`, or a headless Wayland compositor (`weston --backend=headless --socket=NAME
--width=1920 --height=1200`, then `WAYLAND_DISPLAY=NAME npm run test:ui` with `DISPLAY`
unset). The screen must fit the 1460×940 window: on a smaller one (xvfb-run's default
640×480, weston's 1024×640) the Runtime Explorer footer covers rows and writes.e2e fails.

## Security boundaries

The renderer is sandboxed, has no Node integration, and uses a narrow preload API.
New windows, navigation, and browser permission requests are denied. The selected
workspace is the file boundary; IPC cannot select arbitrary save targets. Search
and preview do not execute GML. Runtime transport is local-only. It is read-only except
for Tier B scalar writes, which need **Enable writes** (a warning dialog) on each
connection; the write-session nonce stays in the main process, which refuses writes for
a process without one. Reconnecting is read-only again and never re-applies edits.

### Editing runtime values (Tier B)

In the Runtime Explorer, click **Enable writes…** and confirm. Editable value cells
(real, int32, int64, bool, string, and the movement/drawing builtins listed in
`runtime/README.md`) are underlined: double-click one, or focus it and press Enter.
**Enter** applies, **Escape** discards. The cell then shows the game's readback, not the
typed text; a clamp or override shows as "game holds …". Invalid text is refused before
sending. A value the game changed since it was read is refused as stale (refresh first);
a destroyed instance, room change or restarted process is refused too. **Write history**
lists each attempt; **Undo** writes the old value back only if the field still holds the
value that was written. Everything else stays read-only, with the reason as a tooltip.

Dependencies are version-pinned in `package-lock.json`. Source follows the parent
repository's license; dependencies keep their own licenses. The YYToolkit bridge
uses the existing SDK, with the licensing obligations documented by that SDK.
