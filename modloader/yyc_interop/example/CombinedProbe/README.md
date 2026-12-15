# CombinedProbe (test fixture for CombinedHooksDemo)

Not a playable mod. A loose GML mod for DELTARUNE Chapter 2 that, together with
`CombinedHooksDemo.dll`, tests observers, native replacement and post-hooks
(`script_hooks.hpp`) together during normal play.

It appends to `obj_time`'s Begin Step (`chapter2_windows/code/gml_Object_obj_time_Step_1.append.gml`):

- calls the recursive `rp_sum(10)` every frame and counts results other than 55;
- F8 in the overworld starts encounter 56 (3 Swatchlings), to reach a battle quickly;
- every 300 frames appends a line to `combined_probe.log` in the save folder.

## Install

```
<game>\mods\CombinedProbe\chapter2_windows\code\gml_Object_obj_time_Step_1.append.gml   (this folder)
<game>\mods\CombinedProbe\chapter2_windows\code\gml_GlobalScript_rp_probe.gml          (copy of ../ReplaceProbe/code/)
<game>\mods\aurie\CombinedHooksDemo.dll                                                 (build.sh / build.bat)
<game>\combined_hooks_demo.ini                                                          (optional)
```

`combined_hooks_demo.ini`, e.g.:

```ini
[demo]
hooks=1
report_every=900
```

`hooks=0` registers nothing and only logs frame times, as a baseline. The other options
(`prepost=`, `replace=`, `verify_every=`, `recurse=`, `recurse_add=`, `census=`) are listed at the
top of `CombinedHooksDemo.cpp`.

## Run

Start DELTARUNE, choose Chapter 2, load a save, talk to someone, and press F8 for a battle.
`<game>\combined_hooks_demo.log` gets a report every `report_every` frames. A clean run has:

- `prepost pairing: ... 0 mismatched`;
- `i_ex: ... 0 mismatched), 0 order errors` and `i_ex verify: ... 0 mismatched`;
- `recurse pairing: ... 0 mismatched` and `rp_sum(10): ... 0 wrong`;
- `rp_add from rp_sum(1): ... no drift`;
- `frame-boundary check: 0 frames ...`, `0 orphan stubs`, `return path: 0 pending ... 0 stale`.

Remove the mod, the DLL, the ini and the log afterwards. The run changes the save folder only
if you save in game.
