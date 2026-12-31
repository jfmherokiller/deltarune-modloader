#!/usr/bin/env bash
# Linux CI (.github/workflows/linux-ci.yml), also runnable locally: builds every plugin with
# clang-cl against an MSVC sysroot (tools/clang-cl-env.sh), runs the plugin tests, and builds and
# runs the editor's native test suite under wine. Any failing step fails the script.
#   tools/ci_linux.sh            all stages
#   tools/ci_linux.sh <stage>... compiler-tests | plugins | plugin-tests | editor-native | editor-node |
#                                editor-app
# Needs clang, lld, llvm (llvm-readobj), wine, node/npm, xvfb-run (editor-app), a C++20 host
# compiler and the YYToolkit submodule. compiler-tests needs only python3, the .NET 10 SDK and the
# UndertaleModTool submodule (recursive).
set -euo pipefail
cd "$(dirname "$0")/.."
ROOT=$PWD
export WINEDEBUG=${WINEDEBUG:--all}
WINE=${WINE:-wine}
step() { echo; echo "::group::$*" 2>/dev/null || true; echo "== $*"; }
endstep() { echo "::endgroup::"; }

# Windows-only Aurie/YYTK plugins: each <dir>/build.sh builds <dir>/build/*.dll, and every one of
# those DLLs is load-tested under wine (all export ModuleInitialize).
PLUGINS=(modloader/yytk_plugin modloader/yytk_probe modloader/loosemods modloader/modhost
    modloader/yyc_interop modloader/yyc_runtime_dump modloader/yyc_vm_probe)

compiler_tests() {
    # Without dotnet the decompiler round-trip tests skip silently, so require it. The tests that
    # need a game's data.win still skip where no game is installed.
    step "loose-mod compiler build and compiler/tests"
    command -v dotnet >/dev/null || { echo "dotnet missing: compiler-tests needs the .NET 10 SDK" >&2; exit 1; }
    compiler/build.sh linux-x64
    python3 -m unittest discover -s compiler/tests -v
    endstep
}

plugins() {
    step "build version.dll, YYToolkit and plugins (clang-cl)"
    modloader/build.sh
    tools/build_yytoolkit.sh out/yytk
    for p in "${PLUGINS[@]}"; do "$p/build.sh"; done
    endstep
}

plugin_tests() {
    step "plugin unit tests (native)"
    modloader/modhost/build.sh test
    modloader/loosemods/build.sh test
    python3 -m unittest discover -s scripts/tests -v
    endstep

    # YYToolkit fork: callback dispatch vs add/remove race (ROADMAP 21). Host build under ASan/UBSan
    # and TSan; the SRWLOCK (Windows) path runs under wine in the next step.
    step "YYToolkit callback list test (native, sanitizers)"
    mkdir -p out/ci
    CBTEST=external/YYToolkit/YYToolkit/tests/callback_list_test.cpp
    "${CXX:-c++}" -std=c++20 -Wall -Wextra -O1 -g -fsanitize=address,undefined "$CBTEST" -pthread -o out/ci/callback-list-asan
    out/ci/callback-list-asan
    "${CXX:-c++}" -std=c++20 -Wall -Wextra -O1 -g -fsanitize=thread "$CBTEST" -pthread -o out/ci/callback-list-tsan
    out/ci/callback-list-tsan
    # EnumInstanceMembers end-of-enumeration status (ROADMAP 22).
    ENTEST=external/YYToolkit/YYToolkit/tests/enum_members_test.cpp
    "${CXX:-c++}" -std=c++20 -Wall -Wextra -O1 -g -fsanitize=address,undefined "$ENTEST" -o out/ci/enum-members-asan
    out/ci/enum-members-asan
    # Feature query and YYTKHasFeature version gate (ROADMAP 25).
    FQTEST=external/YYToolkit/YYToolkit/tests/feature_query_test.cpp
    "${CXX:-c++}" -std=c++20 -Wall -Wextra -O1 -g -fsanitize=address,undefined "$FQTEST" -o out/ci/feature-query-asan
    out/ci/feature-query-asan
    # Live VM decompilation: unlink round trip over the compiler fixtures + malformed buffers (ROADMAP 68).
    "${CXX:-c++}" -std=c++20 -Wall -Wextra -O1 -g -fsanitize=address,undefined -I modloader/include \
        modloader/gml_runtime/tests/unlink_test.cpp -o out/ci/unlink-asan
    out/ci/unlink-asan compiler/fixtures
    endstep

    step "plugin DLL load tests under wine"
    source tools/clang-cl-env.sh
    mkdir -p out/ci
    clang-cl "${CLCOMMON[@]}" /O1 /MD /W3 /D_CRT_SECURE_NO_WARNINGS /Foout/ci/ tools/ci/dll_smoke.c \
        /Fe:out/ci/dll_smoke.exe /link "${LINKCOMMON[@]}"
    clang-cl "${CLCOMMON[@]}" /std:c++latest /EHsc /O1 /MD /W3 /Foout/ci/ "$CBTEST" \
        /Fe:out/ci/callback_list_test.exe /link "${LINKCOMMON[@]}"
    "$WINE" out/ci/callback_list_test.exe
    clang-cl "${CLCOMMON[@]}" /std:c++latest /EHsc /O1 /MD /W3 /Foout/ci/ "$ENTEST" \
        /Fe:out/ci/enum_members_test.exe /link "${LINKCOMMON[@]}"
    "$WINE" out/ci/enum_members_test.exe
    clang-cl "${CLCOMMON[@]}" /std:c++latest /EHsc /O1 /MD /W3 /Foout/ci/ "$FQTEST" \
        /Fe:out/ci/feature_query_test.exe /link "${LINKCOMMON[@]}"
    "$WINE" out/ci/feature_query_test.exe
    smoke() { "$WINE" out/ci/dll_smoke.exe "$@"; }
    # No mods\ folder next to dll_smoke.exe, so the proxy's DllMain stays inert.
    smoke modloader/build/version.dll GetFileVersionInfoW GetFileVersionInfoSizeW VerQueryValueW --version-proxy
    smoke out/yytk/YYToolkit.dll ModuleInitialize ModuleEntrypoint ModuleOperationCallback __AurieFrameworkInit
    for p in "${PLUGINS[@]}"; do
        dlls=("$p"/build/*.dll)
        [[ -f "${dlls[0]}" ]] || { echo "no DLL built in $p/build" >&2; exit 1; }
        for dll in "${dlls[@]}"; do smoke "$dll" ModuleInitialize __AurieFrameworkInit; done
    done
    endstep
}

editor_native() {
    step "editor native tests (clang-cl, wine)"
    editor/runtime/build.sh test
    editor/runtime/build.sh
    smoke() { "$WINE" out/ci/dll_smoke.exe "$@"; }
    [[ -f out/ci/dll_smoke.exe ]] && smoke editor/runtime/build/RunnerEditor.dll ModuleInitialize ModuleUnload
    endstep
}

editor_node() {
    # The Node suites drive the wine-hosted native fixtures built by editor_native; they skip
    # those tests silently when wine or the .exe is missing, so any skip but the Windows-only
    # pipe-discovery test fails CI.
    step "editor Node tests (native transport under wine)"
    [[ -f editor/runtime/build/native-tests.exe && -f editor/runtime/build/inspector-transport-tests.exe ]] \
        || { echo "editor native test executables missing: run the editor-native stage first" >&2; exit 1; }
    log=$(mktemp)
    (cd editor && node --test --test-reporter=spec tests/*.test.cjs runtime/tests/native-interop.cjs) 2>&1 | tee "$log"
    unexpected=$(grep '# SKIP' "$log" | grep -v 'discovers exact per-PID pipe names' || true)
    rm -f "$log"
    [[ -z "$unexpected" ]] || { echo "unexpected skipped tests:" >&2; echo "$unexpected" >&2; exit 1; }
    endstep
}

editor_app() {
    # Build the Runner Studio Electron app itself (not only its native bridge), then start the
    # packaged Linux build headlessly and require it to load its window and exit.
    step "Runner Studio app package (Electron)"
    [[ -f editor/runtime/build/RunnerEditor.dll ]] || { echo "RunnerEditor.dll missing: run editor-native first" >&2; exit 1; }
    (cd editor && npm ci --no-audit --no-fund)
    node editor/scripts/package.cjs --out out/runner-studio-linux --runtime-dll editor/runtime/build/RunnerEditor.dll
    [[ -x out/runner-studio-linux/RunnerStudio && -f out/runner-studio-linux/resources/app/main.cjs && \
       -f out/runner-studio-linux/resources/app/node_modules/ace-builds/src-noconflict/ace.js && \
       -f out/runner-studio-linux/runtime/RunnerEditor.dll ]] || { echo "incomplete Runner Studio package" >&2; exit 1; }
    log=$(mktemp)
    RUNNER_STUDIO_SMOKE_EXIT=1 timeout 60 xvfb-run -a out/runner-studio-linux/RunnerStudio --no-sandbox \
        --user-data-dir="$(mktemp -d)" 2>&1 | tee "$log"
    grep -q 'Runner Studio smoke: window loaded' "$log" || { rm -f "$log"; echo "Runner Studio did not load" >&2; exit 1; }
    rm -f "$log"
    endstep
}

stages=("$@")
[[ ${#stages[@]} -gt 0 ]] || stages=(compiler-tests plugins plugin-tests editor-native editor-node editor-app)
for s in "${stages[@]}"; do
    case $s in
        compiler-tests) compiler_tests ;;
        plugins) plugins ;;
        plugin-tests) plugin_tests ;;
        editor-native) editor_native ;;
        editor-node) editor_node ;;
        editor-app) editor_app ;;
        *) echo "unknown stage $s" >&2; exit 2 ;;
    esac
done
echo; echo "Linux CI: all stages passed (${stages[*]})"
