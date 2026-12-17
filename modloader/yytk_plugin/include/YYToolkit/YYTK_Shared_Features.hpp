// File: YYTK_Shared_Features.hpp
//
// Feature IDs for YYTKInterface::HasFeature, and the YYTKHasFeature() helper that plugins should call.
// Kept free of Aurie/YYTK/Windows headers so host-compiled unit tests can include it.
//
// Why: a plugin built against newer headers can call interface methods (or rely on behaviour)
// that an older YYToolkit.dll does not have. Calling a vtable slot past the end of an older
// interface jumps into data and crashes the game. The version tells you which slots exist;
// the feature query tells you what a given build implements.
//
// Rules for plugins:
//  - HasFeature itself exists only from 5.1 on. Do not call YYTKInterface::HasFeature directly;
//    call YYTKHasFeature(), which checks QueryVersion first and returns false on older builds.
//  - On a build older than 5.1 every feature reads as absent, even if that build happened to
//    contain the code (e.g. fork builds 85ce5b9..25d65ea already had ExecuteCodeObject).
//
// Rules for YYToolkit:
//  - IDs are append-only. Never renumber or reuse one; 0 is never a feature.
//  - A new ID goes with a YYTK_MINOR bump when it adds interface methods.
//  - The DLL's answer comes from YkIsFeatureSupported (Module Interface/MI_Features.hpp), not
//    from this header, so a plugin always learns what the running DLL supports.

#ifndef YYTK_SHARED_FEATURES_H_
#define YYTK_SHARED_FEATURES_H_

#include <cstdint>

// First YYTK_MINOR (with YYTK_MAJOR 5) whose YYTKInterface has HasFeature.
#define YYTK_FEATURE_QUERY_MAJOR 5
#define YYTK_FEATURE_QUERY_MINOR 1

namespace YYTK
{
	enum YYTKFeature : uint32_t
	{
		// Never supported. Useful as a sentinel.
		YYTK_FEATURE_NONE = 0,

		// YYTKInterface::ExecuteCodeObject and YYTKInterface::IsYYCRunner are implemented.
		YYTK_FEATURE_EXECUTE_CODE_OBJECT = 1,

		// Callback dispatch is safe against add/remove while it runs (fork ROADMAP 21):
		// a callback may call RemoveCallback/CreateCallback (also on itself) or trigger a module
		// unload; a removed callback never starts after RemoveCallback returns, one added during
		// a dispatch first runs on the next dispatch. It does not wait for an invocation that is
		// already running on another thread.
		YYTK_FEATURE_SAFE_CALLBACK_DISPATCH = 2,

		// EnumInstanceMembers returns AURIE_SUCCESS after a full traversal, for an instance with
		// no members, and when the callback stops early (fork ROADMAP 22). Older builds return
		// AURIE_OBJECT_NOT_FOUND unless the callback stopped the walk.
		YYTK_FEATURE_ENUM_MEMBERS_SUCCESS_STATUS = 3,
	};

	// True if a build reporting Major.Minor has YYTKInterface::HasFeature.
	constexpr bool YYTKVersionHasFeatureQuery(short Major, short Minor)
	{
		return Major == YYTK_FEATURE_QUERY_MAJOR && Minor >= YYTK_FEATURE_QUERY_MINOR;
	}

	// Version-checked feature query. TInterface is YYTKInterface (a template only so this header
	// needs no interface definition). Returns false for a null interface, a build older than 5.1,
	// another major version, or a feature the build does not implement.
	template <typename TInterface>
	inline bool YYTKHasFeature(TInterface* Interface, YYTKFeature Feature)
	{
		if (!Interface)
			return false;

		short major = 0, minor = 0, patch = 0;
		Interface->QueryVersion(major, minor, patch);
		if (!YYTKVersionHasFeatureQuery(major, minor))
			return false;

		return Interface->HasFeature(Feature);
	}
}

#endif // YYTK_SHARED_FEATURES_H_
