#pragma once
#include "Automation.hpp"
#include "RuntimeBridge.hpp"
#include "LiveCode.hpp"
namespace Aurie { struct AurieModule; }
namespace YYTK { struct YYTKInterface; struct RValue; struct CInstance; }
namespace RunnerEditor {
// Production runner adapter. Construct/configure/hook only on the established game thread (the
// first EVENT_OBJECT_CALL); all methods are subsequently used there by AutomationController.
class GameAutomationBackend final : public AutoBackend {
public:
    GameAutomationBackend(YYTK::YYTKInterface* yytk, Aurie::AurieModule* module, enum RunnerType* runner);
    bool Install(TextCapture* capture); // hook draw_text* once; true even if a subset is absent
    bool Installed() const { return installed_; }
    std::string NewNonce() override;
    bool Room(std::string& name, int32_t& index) override;
    double Fps() override;
    std::string DataDir() override;
    const char* RunnerType() override;
    bool InstanceExists(const std::string& object, bool& exists, std::string& err) override;
    bool GlobalValue(const std::string& name, int32_t index, AutoValue& out, std::string& err) override;
    bool Key(uint8_t vk, bool down) override;
    bool KeyState(uint8_t vk, bool& pressed, bool& held) override;
    bool EvalAvailable(std::string& why) override;
    bool Eval(const std::string& source, bool global, int32_t self, AutoValue& out, std::string& err) override;
    std::string FontName(int32_t font) override;
    uint32_t TextHooks() override { return textHooks_; }
    // Detour entry points are public only because the static hook table needs their exact
    // addresses; callers never invoke them directly.
    static void Draw(uint8_t fn, YYTK::RValue& result, YYTK::CInstance* self, YYTK::CInstance* other, int argc, YYTK::RValue args[]);
    static void HookDrawText(YYTK::RValue& result, YYTK::CInstance* self, YYTK::CInstance* other, int argc, YYTK::RValue args[]);
    static void HookDrawTextExt(YYTK::RValue& result, YYTK::CInstance* self, YYTK::CInstance* other, int argc, YYTK::RValue args[]);
    static void HookDrawTextTransformed(YYTK::RValue& result, YYTK::CInstance* self, YYTK::CInstance* other, int argc, YYTK::RValue args[]);
    static void HookDrawTextColour(YYTK::RValue& result, YYTK::CInstance* self, YYTK::CInstance* other, int argc, YYTK::RValue args[]);
    static void HookDrawTextExtTransformed(YYTK::RValue& result, YYTK::CInstance* self, YYTK::CInstance* other, int argc, YYTK::RValue args[]);
    static void HookDrawTextExtColour(YYTK::RValue& result, YYTK::CInstance* self, YYTK::CInstance* other, int argc, YYTK::RValue args[]);
    static void HookDrawTextTransformedColour(YYTK::RValue& result, YYTK::CInstance* self, YYTK::CInstance* other, int argc, YYTK::RValue args[]);
    static void HookDrawTextExtTransformedColour(YYTK::RValue& result, YYTK::CInstance* self, YYTK::CInstance* other, int argc, YYTK::RValue args[]);
private:
    YYTK::YYTKInterface* yytk_; Aurie::AurieModule* module_; enum RunnerType* runner_; TextCapture* capture_ = nullptr;
    bool installed_ = false; uint32_t textHooks_ = 0;
};
}
