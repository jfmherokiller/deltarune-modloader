// Production LiveBackend: the process-wide GmlRuntime (modloader/include/gml_runtime.hpp).
// Compile errors come back from gmlrt::ApplyLive as Underanalyzer's text ("... around line N,
// column M"), which Runner Studio maps onto the editor buffer.
#include "LiveCode.hpp"
#include <gml_runtime.hpp>
#include <windows.h>
namespace RunnerEditor {
namespace {
// The folder of this process's data.win relative to the game folder (see DataDirFromCommandLine).
std::string ProcessDataDir() {
    wchar_t exe[MAX_PATH * 2] = {};
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
    if (n == 0 || n >= MAX_PATH * 2) return {};
    std::wstring dir(exe, n);
    const size_t slash = dir.find_last_of(L"\\/");
    dir = slash == std::wstring::npos ? std::wstring() : dir.substr(0, slash);
    const wchar_t* cmd = GetCommandLineW();
    return cmd ? DataDirFromCommandLine(cmd, dir) : std::string();
}
struct GmlRuntimeBackend final : LiveBackend {
    bool Ready(std::string& err) override { return gmlrt::CompilerState() == gmlrt::CompilerReady && gmlrt::Ready(err); }
    int Apply(const std::string& target, const std::string& source, std::string& err) override { return gmlrt::ApplyLive(target, source, err); }
    bool Revert(int id, std::string& err) override { return gmlrt::RevertLive(id, err); }
    bool Decompile(const std::string& target, LiveDecompiled& out, std::string& err) override {
        gmlrt::DecompileInfo info;
        if (!gmlrt::DecompileLive(target, out.source, err, &info)) return false;
        out.entry = info.entry; out.dataDir = ProcessDataDir(); out.bytes = info.bytes; out.digest = info.digest; out.liveId = info.liveId; out.body = info.body;
        return true;
    }
};
}
LiveBackend& GmlRuntimeLiveBackend() { static GmlRuntimeBackend backend; return backend; }
}
