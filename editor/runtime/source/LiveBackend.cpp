// Production LiveBackend: the process-wide GmlRuntime (modloader/include/gml_runtime.hpp).
// Compile errors come back from gmlrt::ApplyLive as Underanalyzer's text ("... around line N,
// column M"), which Runner Studio maps onto the editor buffer.
#include "LiveCode.hpp"
#include <gml_runtime.hpp>
namespace RunnerEditor {
namespace {
struct GmlRuntimeBackend final : LiveBackend {
    bool Ready(std::string& err) override { return gmlrt::CompilerState() == gmlrt::CompilerReady && gmlrt::Ready(err); }
    int Apply(const std::string& target, const std::string& source, std::string& err) override { return gmlrt::ApplyLive(target, source, err); }
    bool Revert(int id, std::string& err) override { return gmlrt::RevertLive(id, err); }
    bool Decompile(const std::string& target, LiveDecompiled& out, std::string& err) override {
        gmlrt::DecompileInfo info;
        if (!gmlrt::DecompileLive(target, out.source, err, &info)) return false;
        out.entry = info.entry; out.bytes = info.bytes; out.digest = info.digest; out.liveId = info.liveId; out.body = info.body;
        return true;
    }
};
}
LiveBackend& GmlRuntimeLiveBackend() { static GmlRuntimeBackend backend; return backend; }
}
