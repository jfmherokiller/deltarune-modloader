#include "AutomationBackend.hpp"
#include "InspectorSampler.hpp"
#include "RuntimeBridge.hpp"
#include <YYToolkit/YYTK_Shared.hpp>
#include <gml_runtime.hpp>
#include <bcrypt.h>
#include <charconv>
#include <cmath>
#include <windows.h>
namespace RunnerEditor {
using namespace YYTK;
using namespace Aurie;
namespace {
GameAutomationBackend* g_AutoHook = nullptr;
using Hook = void(*)(RValue&, CInstance*, CInstance*, int, RValue[]);
const char* kDrawNames[TextFunctionCount] = {"draw_text", "draw_text_ext", "draw_text_transformed", "draw_text_colour", "draw_text_ext_transformed", "draw_text_ext_colour", "draw_text_transformed_colour", "draw_text_ext_transformed_colour"};
Hook kHooks[TextFunctionCount] = {GameAutomationBackend::HookDrawText, GameAutomationBackend::HookDrawTextExt, GameAutomationBackend::HookDrawTextTransformed, GameAutomationBackend::HookDrawTextColour, GameAutomationBackend::HookDrawTextExtTransformed, GameAutomationBackend::HookDrawTextExtColour, GameAutomationBackend::HookDrawTextTransformedColour, GameAutomationBackend::HookDrawTextExtTransformedColour};
TRoutine kOriginal[TextFunctionCount]{};
std::string DataDir() {
    wchar_t exe[MAX_PATH * 2]{}; const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
    if (!n || n >= MAX_PATH * 2) return {};
    std::wstring dir(exe, n); const size_t slash = dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) dir.resize(slash);
    const wchar_t* cmd = GetCommandLineW(); return cmd ? DataDirFromCommandLine(cmd, dir) : std::string();
}
void Value(const RValue& in, AutoValue& out) {
    out = {}; out.truncated = false;
    switch (in.m_Kind) {
    case VALUE_REAL: out.kind = AutoValue::Number; out.number = in.m_Real; out.text = std::to_string(in.m_Real); out.type = "real"; break;
    case VALUE_INT32: out.kind = AutoValue::Number; out.number = static_cast<double>(in.m_i32); out.text = std::to_string(in.m_i32); out.type = "int32"; break;
    case VALUE_INT64: out.kind = AutoValue::Number; out.number = static_cast<double>(in.m_i64); out.text = std::to_string(in.m_i64); out.type = "int64"; break;
    case VALUE_BOOL: out.kind = AutoValue::Number; out.number = in.ToBoolean() ? 1 : 0; out.text = in.ToBoolean() ? "true" : "false"; out.type = "bool"; break;
    case VALUE_STRING: out.kind = AutoValue::String; out.text = InspectText(in.ToCString(), AutoEvalResultMax); out.truncated = out.text.size() < strlen(in.ToCString()); out.type = "string"; break;
    case VALUE_UNDEFINED: out.kind = AutoValue::Undefined; out.text = "undefined"; out.type = "undefined"; break;
    default: out.kind = AutoValue::Other; out.text = "[opaque]"; out.type = "opaque"; break;
    }
}
bool Call(YYTKInterface* y, const char* name, RValue& result, std::initializer_list<RValue> args) {
    return AurieSuccess(y->CallBuiltinEx(result, name, nullptr, nullptr, args));
}
}
GameAutomationBackend::GameAutomationBackend(YYTKInterface* yytk, AurieModule* module, enum RunnerType* runner) : yytk_(yytk), module_(module), runner_(runner) {}
std::string GameAutomationBackend::NewNonce() {
    unsigned char random[AutoNonceHex / 2]{};
    if (BCryptGenRandom(nullptr, random, sizeof(random), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) return {};
    static constexpr char hex[] = "0123456789abcdef"; std::string out; out.reserve(AutoNonceHex);
    for (const auto b : random) { out += hex[b >> 4]; out += hex[b & 15]; } SecureZeroMemory(random, sizeof(random)); return out;
}
bool GameAutomationBackend::Room(std::string& name, int32_t& index) {
    RValue room, text;
    if (!AurieSuccess(yytk_->GetBuiltin("room", nullptr, NULL_INDEX, room)) || !Call(yytk_, "room_get_name", text, {room}) || text.m_Kind != VALUE_STRING) return false;
    name = InspectText(text.ToCString(), 512); index = static_cast<int32_t>(room.m_Real); return true;
}
double GameAutomationBackend::Fps() { RValue r; return AurieSuccess(yytk_->GetBuiltin("fps", nullptr, NULL_INDEX, r)) ? r.m_Real : -1; }
std::string GameAutomationBackend::DataDir() { return ::RunnerEditor::DataDir(); }
const char* GameAutomationBackend::RunnerType() { return *runner_ == RunnerType::VM ? "vm" : *runner_ == RunnerType::YYC ? "yyc" : "unknown"; }
bool GameAutomationBackend::InstanceExists(const std::string& object, bool& exists, std::string& err) {
    RValue asset, r;
    if (!Call(yytk_, "asset_get_index", asset, {RValue(std::string_view(object))}) || !Call(yytk_, "instance_exists", r, {asset})) { err = "Runner cannot resolve object or instance_exists"; return false; }
    exists = r.ToBoolean(); return true;
}
bool GameAutomationBackend::GlobalValue(const std::string& name, int32_t index, AutoValue& out, std::string& err) {
    RValue r;
    if (!Call(yytk_, "variable_global_get", r, {RValue(std::string_view(name))})) { err = "variable_global_get unavailable"; return false; }
    if (index >= 0) { err = "Indexed globals are not supported by this runner adapter"; return false; }
    Value(r, out); return true;
}
bool GameAutomationBackend::Key(uint8_t vk, bool down) { RValue r; return Call(yytk_, down ? "keyboard_key_press" : "keyboard_key_release", r, {RValue(static_cast<double>(vk))}); }
bool GameAutomationBackend::KeyState(uint8_t vk, bool& pressed, bool& held) { RValue a, b; if (!Call(yytk_, "keyboard_check_pressed", a, {RValue(static_cast<double>(vk))}) || !Call(yytk_, "keyboard_check", b, {RValue(static_cast<double>(vk))})) return false; pressed=a.ToBoolean(); held=b.ToBoolean(); return true; }
bool GameAutomationBackend::EvalAvailable(std::string& why) { return gmlrt::CompilerState() == gmlrt::CompilerReady && gmlrt::Ready(why); }
bool GameAutomationBackend::Eval(const std::string& source, bool global, int32_t selfId, AutoValue& out, std::string& err) {
    CInstance* self = nullptr;
    if (!global) { self = ResolveRunnerInstance(yytk_, selfId); if (!self) { err = "Target instance no longer exists"; return false; } }
    else if (!AurieSuccess(yytk_->GetGlobalInstance(&self)) || !self) { err = "Global instance unavailable"; return false; }
    RValue r;
    if (!gmlrt::CompileAndRun(source, self, r, err)) return false;
    Value(r, out); return true;
}
std::string GameAutomationBackend::FontName(int32_t font) { RValue r; return Call(yytk_, "font_get_name", r, {RValue(static_cast<double>(font))}) && r.m_Kind == VALUE_STRING ? InspectText(r.ToCString(), 256) : std::string(); }
void GameAutomationBackend::Draw(uint8_t fn, RValue& result, CInstance* self, CInstance* other, int argc, RValue args[]) {
    // x/y/text are the first three arguments throughout the draw_text* family. Capture only known
    // VALUE_STRING data; never ask the runner to stringify arbitrary values from its draw path.
    if (g_AutoHook && g_AutoHook->capture_ && argc >= 3 && args[2].m_Kind == VALUE_STRING) g_AutoHook->capture_->Add(fn, args[2].ToCString(), args[0].m_Real, args[1].m_Real);
    if (kOriginal[fn]) kOriginal[fn](result, self, other, argc, args);
}
void GameAutomationBackend::HookDrawText(RValue& r,CInstance* s,CInstance* o,int c,RValue a[]){ Draw(0,r,s,o,c,a); }
void GameAutomationBackend::HookDrawTextExt(RValue& r,CInstance* s,CInstance* o,int c,RValue a[]){ Draw(1,r,s,o,c,a); }
void GameAutomationBackend::HookDrawTextTransformed(RValue& r,CInstance* s,CInstance* o,int c,RValue a[]){ Draw(2,r,s,o,c,a); }
void GameAutomationBackend::HookDrawTextColour(RValue& r,CInstance* s,CInstance* o,int c,RValue a[]){ Draw(3,r,s,o,c,a); }
void GameAutomationBackend::HookDrawTextExtTransformed(RValue& r,CInstance* s,CInstance* o,int c,RValue a[]){ Draw(4,r,s,o,c,a); }
void GameAutomationBackend::HookDrawTextExtColour(RValue& r,CInstance* s,CInstance* o,int c,RValue a[]){ Draw(5,r,s,o,c,a); }
void GameAutomationBackend::HookDrawTextTransformedColour(RValue& r,CInstance* s,CInstance* o,int c,RValue a[]){ Draw(6,r,s,o,c,a); }
void GameAutomationBackend::HookDrawTextExtTransformedColour(RValue& r,CInstance* s,CInstance* o,int c,RValue a[]){ Draw(7,r,s,o,c,a); }
bool GameAutomationBackend::Install(TextCapture* capture) {
    if (installed_) return true;
    capture_ = capture; g_AutoHook = this;
    for (uint8_t i = 0; i < TextFunctionCount; ++i) {
        PVOID target = nullptr;
        if (!AurieSuccess(yytk_->GetNamedRoutinePointer(kDrawNames[i], &target)) || !target) continue;
        if (AurieSuccess(MmCreateHook(module_, (std::string("RunnerAuto_") + kDrawNames[i]).c_str(), target, reinterpret_cast<PVOID>(kHooks[i]), reinterpret_cast<PVOID*>(&kOriginal[i])))) ++textHooks_;
    }
    installed_ = true; return true;
}
}
