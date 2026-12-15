#!/usr/bin/env bash
# Builds build/ModHost.dll and the example build/HelloPlugin.dll.
# `build.sh test` builds and runs the manifest/load-order and mod storage tests with the host C++ compiler.
set -euo pipefail
cd "$(dirname "$0")"
if [[ "${1:-}" == test ]]; then
    mkdir -p build
    "${CXX:-c++}" -std=c++20 -Wall -Wextra -O1 tests/resolve.cpp source/Manifest.cpp -o build/resolve-tests
    "${CXX:-c++}" -std=c++20 -Wall -Wextra -O1 tests/storage.cpp source/Storage.cpp -o build/storage-tests
    build/resolve-tests
    exec build/storage-tests
fi
B=../build_yytk_plugin.sh
"$B" . ModHost /I include source/ModuleMain.cpp source/Manifest.cpp source/Storage.cpp \
    source/GmlBuiltins.cpp source/SandboxHook.cpp
"$B" . HelloPlugin /I include example/HelloPlugin.cpp
