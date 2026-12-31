#!/usr/bin/env bash
# Builds build/LooseMods.dll (the loose-mod Aurie module; see README.md).
# `build.sh test` builds and runs the redirects.txt tests with the host C++ compiler.
set -euo pipefail
if [[ "${1:-}" == test ]]; then
    cd "$(dirname "$0")"
    mkdir -p build
    "${CXX:-c++}" -std=c++20 -Wall -Wextra -O1 tests/redirects.cpp -o build/redirects-tests
    exec build/redirects-tests
fi
exec "$(dirname "$0")/../build_yytk_plugin.sh" "$(dirname "$0")" LooseMods source/ModuleMain.cpp
