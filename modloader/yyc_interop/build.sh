#!/usr/bin/env bash
# Builds the example mods build/YYCHookDemo.dll (YYC) and, for both runners,
# build/ScriptHookDemo.dll, build/PostHookDemo.dll, build/ReplaceDemo.dll and
# build/CombinedHooksDemo.dll.
# yyc_interop.hpp and vm_hooks.hpp are header-only: add include/ to a plugin's include path
# to use them (build_yytk_plugin.sh does).
# The helper runs through `bash`: on an ntfs3/NTFS mount the scripts may lack the exec bit.
set -euo pipefail
D="$(dirname "$0")"
B="$D/../build_yytk_plugin.sh"
bash "$B" "$D" YYCHookDemo example/HookDemo.cpp
bash "$B" "$D" ScriptHookDemo example/ScriptHookDemo.cpp
bash "$B" "$D" PostHookDemo example/PostHookDemo.cpp
bash "$B" "$D" ReplaceDemo example/ReplaceDemo.cpp
bash "$B" "$D" CombinedHooksDemo example/CombinedHooksDemo.cpp
