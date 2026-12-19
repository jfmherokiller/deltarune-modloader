// Link-only live channel stubs for transport suites. LiveCode.cpp is built into RunnerEditor.dll.
#include "../source/LiveCode.hpp"
namespace RunnerEditor {
bool ParseLiveRequest(std::string_view, LiveRequest&) { return false; }
std::string EncodeLiveResponse(const LiveResponse&) { return {}; }
}
