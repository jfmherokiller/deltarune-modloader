#!/usr/bin/env bash
# Builds build/GmlRuntimeProbe.dll (the shared-runtime test plugin), build/LiveReplaceProbe.dll
# (live replacement, ROADMAP 42), build/FunctionDeclProbe.dll (functions declared in runtime GML,
# ROADMAP 43; see README.md), build/LiveContextProbe.dll (names from the running game, ROADMAP 44) and the
# clrhost-test host (Windows .exe via clang-cl, plus a native Linux build when g++ is present).
# The runtime itself has no DLL of its own: plugins compile source/GmlRuntime.cpp and
# source/ClrHost.cpp in (compiler/RunnerCompiler/build.sh does).
set -euo pipefail
cd "$(dirname "$0")"
bash ../build_yytk_plugin.sh . GmlRuntimeProbe tests/GmlRuntimeProbe.cpp source/GmlRuntime.cpp source/ClrHost.cpp
bash ../build_yytk_plugin.sh . LiveReplaceProbe tests/LiveReplaceProbe.cpp source/GmlRuntime.cpp source/ClrHost.cpp
bash ../build_yytk_plugin.sh . FunctionDeclProbe tests/FunctionDeclProbe.cpp source/GmlRuntime.cpp source/ClrHost.cpp
bash ../build_yytk_plugin.sh . LiveContextProbe tests/LiveContextProbe.cpp source/GmlRuntime.cpp source/ClrHost.cpp
source ../../tools/clang-cl-env.sh
clang-cl "${CLCOMMON[@]}" /std:c++latest /EHsc /O2 /MD /W3 /DNDEBUG /DNOMINMAX /Fobuild/ \
    source/ClrHost.cpp tests/clrhost-test.cpp /Fe:build/clrhost-test.exe /link "${LINKCOMMON[@]}"
if command -v g++ >/dev/null; then
    g++ -std=c++20 -O1 -Wall source/ClrHost.cpp tests/clrhost-test.cpp -ldl -o build/clrhost-test
    # live decompilation: unlink round trip + malformed buffers (ROADMAP 68), host only
    g++ -std=c++20 -O1 -g -Wall -Wextra -fsanitize=address,undefined -I ../include tests/unlink_test.cpp -o build/unlink-test
fi
echo "Built modloader/gml_runtime/build/{GmlRuntimeProbe.dll,LiveReplaceProbe.dll,FunctionDeclProbe.dll,LiveContextProbe.dll,clrhost-test.exe} - NOT INSTALLED"
