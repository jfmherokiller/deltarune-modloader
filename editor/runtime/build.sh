#!/usr/bin/env bash
# Linux counterpart of build.bat: clang-cl + lld-link. `build.sh test` builds the six native
# test executables and runs them under wine (WINE=... to pick another binary).
cd "$(dirname "$0")"
source ../../tools/clang-cl-env.sh
mkdir -p build
CXX=(clang-cl "${CLCOMMON[@]}" /EHsc /O2 /MD /W4 /DNOMINMAX /Fobuild/)
LIBS=(user32.lib advapi32.lib ws2_32.lib bcrypt.lib)
if [[ "${1:-}" == test ]]; then
    WINE=${WINE:-wine}
    # The relay tests publish and delete RunnerEditor-<wine pid>-<prefix scope>.json. The scope
    # keeps prefixes apart, but a test relay shares this wine prefix (and maybe a PID) with a game
    # started from it, so tests still get a private registry directory.
    if [[ -z ${RUNNER_STUDIO_RUNTIME_DIR:-} ]]; then
        RUNNER_STUDIO_RUNTIME_DIR=$(mktemp -d "${TMPDIR:-/tmp}/runner-registry-XXXXXX")
        export RUNNER_STUDIO_RUNTIME_DIR
        trap 'rm -rf "$RUNNER_STUDIO_RUNTIME_DIR"' EXIT
    fi
    run() { echo "== $1"; WINEDEBUG=-all "$WINE" "build/$1"; }
    "${CXX[@]}" /std:c++20 tests/native.cpp source/RuntimeBridge.cpp source/TcpRelay.cpp source/InspectorBridge.cpp source/LiveCode.cpp source/Automation.cpp \
        source/InspectorProtocol.cpp source/ScalarWrite.cpp source/InspectorValue.cpp /Fe:build/native-tests.exe /link "${LINKCOMMON[@]}" "${LIBS[@]}"
    run native-tests.exe
    "${CXX[@]}" /std:c++20 tests/inspector.cpp source/InspectorProtocol.cpp source/InspectorValue.cpp \
        /Fe:build/inspector-tests.exe /link "${LINKCOMMON[@]}"
    run inspector-tests.exe
    "${CXX[@]}" /std:c++20 tests/inspector-transport.cpp source/InspectorBridge.cpp source/LiveCode.cpp source/Automation.cpp \
        source/InspectorProtocol.cpp source/ScalarWrite.cpp source/InspectorValue.cpp source/RuntimeBridge.cpp source/TcpRelay.cpp /Fe:build/inspector-transport-tests.exe /link "${LINKCOMMON[@]}" "${LIBS[@]}"
    run inspector-transport-tests.exe
    "${CXX[@]}" /std:c++20 /I tests/fake tests/inspector-sampler.cpp source/InspectorSampler.cpp source/InspectorValue.cpp \
        source/InspectorProtocol.cpp source/ScalarWrite.cpp source/RuntimeBridge.cpp /Fe:build/inspector-sampler-tests.exe /link "${LINKCOMMON[@]}" advapi32.lib
    run inspector-sampler-tests.exe
    "${CXX[@]}" /std:c++20 /I tests/fake tests/scalar-write.cpp source/ScalarWriter.cpp source/ScalarWrite.cpp source/InspectorSampler.cpp \
        source/InspectorValue.cpp source/InspectorProtocol.cpp source/RuntimeBridge.cpp /Fe:build/scalar-write-tests.exe /link "${LINKCOMMON[@]}" advapi32.lib
    run scalar-write-tests.exe
    "${CXX[@]}" /std:c++20 tests/live-code.cpp source/LiveCode.cpp source/RuntimeBridge.cpp \
        /Fe:build/live-code-tests.exe /link "${LINKCOMMON[@]}" "${LIBS[@]}"
    run live-code-tests.exe
    "${CXX[@]}" /std:c++20 tests/automation-protocol.cpp source/Automation.cpp source/LiveCode.cpp source/InspectorProtocol.cpp source/RuntimeBridge.cpp \
        /Fe:build/automation-tests.exe /link "${LINKCOMMON[@]}" "${LIBS[@]}"
    run automation-tests.exe
    exit 0
fi
# Stage CURRENT fork headers only within editor/runtime; do not mutate the sample plugin.
YY=../../external/YYToolkit/YYToolkit
[[ -f "$YY/source/YYTK/Shared/YYTK_Shared.hpp" ]] || { echo "YYToolkit fork missing" >&2; exit 1; }
mkdir -p build/include/YYToolkit build/include/Aurie build/include/FunctionWrapper
cp "$YY"/source/YYTK/Shared/YYTK_Shared* build/include/YYToolkit/
cp "$YY/include/Aurie/shared.hpp" build/include/Aurie/
cp "$YY/include/FunctionWrapper/FunctionWrapper.hpp" build/include/FunctionWrapper/
git -C ../../external/YYToolkit rev-parse HEAD > build/YYTK_SOURCE_COMMIT.txt
"${CXX[@]}" /std:c++latest /LD /DNDEBUG /DYYTK_DEFINE_INTERNAL=0 /I build/include /I ../../modloader/yyc_interop/include /I ../../modloader/include \
    source/ModuleMain.cpp source/RuntimeBridge.cpp source/InspectorBridge.cpp source/InspectorProtocol.cpp \
    source/InspectorValue.cpp source/InspectorSampler.cpp source/ScalarWrite.cpp source/ScalarWriter.cpp source/LiveCode.cpp source/LiveBackend.cpp source/Automation.cpp source/AutomationBackend.cpp source/TcpRelay.cpp \
    ../../modloader/gml_runtime/source/GmlRuntime.cpp ../../modloader/gml_runtime/source/ClrHost.cpp build/include/YYToolkit/YYTK_Shared_Types.cpp \
    /link "${LINKCOMMON[@]}" /OUT:build/RunnerEditor.dll /IMPLIB:build/RunnerEditor.lib /PDB:build/RunnerEditor.pdb \
    /DEBUG /INCREMENTAL:NO "${LIBS[@]}"
echo "Built editor/runtime/build/RunnerEditor.dll - NOT INSTALLED"
