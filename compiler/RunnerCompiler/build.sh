#!/usr/bin/env bash
# Builds compiler/RunnerCompiler/build/RunnerCompiler.dll (YYToolkit v5 plugin, SPIKE). It compiles in
# the shared GML runtime (modloader/gml_runtime/source; see modloader/include/gml_runtime.hpp). The
# clrhost-test host is built by modloader/gml_runtime/build.sh.
cd "$(dirname "$0")"
source ../../tools/clang-cl-env.sh
YY=../../external/YYToolkit/YYToolkit
RT=../../modloader/gml_runtime/source
mkdir -p build/include/YYToolkit build/include/Aurie build/include/FunctionWrapper
cp "$YY"/source/YYTK/Shared/YYTK_Shared* build/include/YYToolkit/
cp "$YY/include/Aurie/shared.hpp" build/include/Aurie/
cp "$YY/include/FunctionWrapper/FunctionWrapper.hpp" build/include/FunctionWrapper/
CXX=(clang-cl "${CLCOMMON[@]}" /std:c++latest /EHsc /O2 /MD /W3 /DNDEBUG /DNOMINMAX /Fobuild/)
"${CXX[@]}" /LD /DYYTK_DEFINE_INTERNAL=0 /I build/include /I native /I ../../modloader/include /I ../../modloader/yyc_interop/include \
    native/ModuleMain.cpp "$RT/GmlRuntime.cpp" "$RT/ClrHost.cpp" build/include/YYToolkit/YYTK_Shared_Types.cpp \
    /link "${LINKCOMMON[@]}" /OUT:build/RunnerCompiler.dll /IMPLIB:build/RunnerCompiler.lib /INCREMENTAL:NO user32.lib shell32.lib
echo "Built compiler/RunnerCompiler/build/RunnerCompiler.dll - NOT INSTALLED"
