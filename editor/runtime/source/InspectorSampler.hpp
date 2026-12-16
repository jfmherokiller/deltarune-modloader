#pragma once
#include "InspectorProtocol.hpp"
namespace YYTK { struct YYTKInterface; struct RValue; struct CInstance; }
namespace RunnerEditor {
// Only call on established game thread. Returns false on SEH/unsafe runner fault;
// normal unavailable/destroyed/budget errors return true with an error page.
bool SampleInspector(YYTK::YYTKInterface* yytk, const InspectRequest& request, InspectResponse& response);
// Shared with ScalarWriter so writes compare and read back exactly what the inspector shows.
// Game thread only. DisplayRunnerValue throws on an invalid string payload.
InspectItem DisplayRunnerValue(const char* name, const YYTK::RValue& value, bool builtin);
// Instance by ID, re-validated through its `id` builtin; nullptr if destroyed or mismatched.
YYTK::CInstance* ResolveRunnerInstance(YYTK::YYTKInterface* yytk, int32_t id);
// Current room name, false if unavailable.
bool RunnerRoomName(YYTK::YYTKInterface* yytk, std::string& room);
// object_get_name(object_index) of a resolved instance, false if unavailable.
bool RunnerObjectName(YYTK::YYTKInterface* yytk, YYTK::CInstance* instance, std::string& name);
}
