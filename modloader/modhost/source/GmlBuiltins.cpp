// GML built-ins for mod storage (docs/mod_storage.md, sections 1 and 4):
//
//   modloader_config_path(mod_id)  -> "<game>\mods\config\<mod_id>.ini"
//   modloader_data_dir(mod_id)     -> "<game>\mods\data\<mod_id>\"
//   modloader_log_dir(mod_id)      -> "<game>\mods\data\<mod_id>\logs\"
//
// Each creates the folders it names and returns "" for an invalid id, a folder that cannot be
// created, or when the save-path-mapper detour is not active (GML could not use the path).
//
// Built-ins exist only after the runner's GEN8 pass calls Register_AllBuiltinFunctions (the only
// function referencing "Fini\n"); on VM games the FUNC chunk is resolved right after, and a name
// missing then ends the game. So a detour on Register_AllBuiltinFunctions adds ours with the
// runner's Function_Add (the only function referencing a string ending in
// "\Code\Code_Function.cpp") once the original returns. The detour is installed from
// ModulePreinitialize. Newer runners YYError on a duplicate name, so each is added once.
//
// kBuiltins is the C++ half of the list; compiler/GmlObjectCompiler/GmlObject.cs
// (ModloaderBuiltins) is the C# half, and compiler/tests/test_modloader_builtins.py keeps the two
// in sync. Keep each entry on one line: { "name", argc, routine }.
#include <YYToolkit/YYTK_Shared.hpp>
#include "RunnerHooks.hpp"
#include "Storage.hpp"
#include <image_scan.hpp>
#include <string>

using namespace Aurie;
using namespace YYTK;

namespace
{
	using PFN_FunctionAdd = void (*)(const char* name, TRoutine routine, int argc);
	using PFN_RegisterAll = void* (*)(void*, void*, void*, void*);

	PFN_FunctionAdd g_FunctionAdd = nullptr;
	PFN_RegisterAll g_OriginalRegisterAll = nullptr;
	bool g_Registered = false;

	void Return(RValue& result, CInstance* self, int argc, RValue* args, modhost::storage::Kind kind)
	{
		(void)self;
		if (!GetInterface())
			return;   // YYToolkit not up yet: result stays undefined
		const modhost::storage::Entry* e = nullptr;
		if (argc >= 1 && args && args[0].m_Kind == VALUE_STRING && modhost::SandboxHookActive())
			e = modhost::storage::Get(args[0].ToString(), kind);
		std::u8string_view text = e ? std::u8string_view((const char8_t*)e->utf8.data(), e->utf8.size()) : u8"";
		result = RValue(text);
	}

	void GmlConfigPath(RValue& r, CInstance* self, CInstance*, int argc, RValue* args) { Return(r, self, argc, args, modhost::storage::Kind::Config); }
	void GmlDataDir(RValue& r, CInstance* self, CInstance*, int argc, RValue* args) { Return(r, self, argc, args, modhost::storage::Kind::Data); }
	void GmlLogDir(RValue& r, CInstance* self, CInstance*, int argc, RValue* args) { Return(r, self, argc, args, modhost::storage::Kind::Logs); }

	struct Builtin { const char* name; int argc; TRoutine routine; };
	const Builtin kBuiltins[] = {
		{ "modloader_config_path", 1, &GmlConfigPath },
		{ "modloader_data_dir", 1, &GmlDataDir },
		{ "modloader_log_dir", 1, &GmlLogDir },
	};

	void* HkRegisterAll(void* a, void* b, void* c, void* d)
	{
		void* ret = g_OriginalRegisterAll(a, b, c, d);
		if (!g_Registered)
		{
			g_Registered = true;
			for (const Builtin& f : kBuiltins)
				g_FunctionAdd(f.name, f.routine, f.argc);   // names are literals: the runner keeps the pointer
			modhost::HostLog("mod storage: added %zu GML built-ins (modloader_config_path, modloader_data_dir, modloader_log_dir)",
				std::size(kBuiltins));
		}
		return ret;
	}
}

namespace modhost
{
	bool GmlBuiltinsRegistered() { return g_Registered; }

	bool InstallGmlBuiltins(AurieModule* module)
	{
		g_FunctionAdd = reinterpret_cast<PFN_FunctionAdd>(modloader::image::FunctionReferencingSuffix("\\Code\\Code_Function.cpp"));
		void* registerAll = modloader::image::FunctionReferencing("Fini\n");
		if (!g_FunctionAdd || !registerAll)
		{
			HostLog("mod storage: %s not found; the modloader_* GML built-ins are not available",
				!g_FunctionAdd ? "Function_Add" : "Register_AllBuiltinFunctions");
			return false;
		}
		PVOID trampoline = nullptr;
		AurieStatus st = MmCreateHook(module, "Register_AllBuiltinFunctions", registerAll,
			reinterpret_cast<PVOID>(&HkRegisterAll), &trampoline);
		if (!AurieSuccess(st))
		{
			HostLog("mod storage: hooking Register_AllBuiltinFunctions failed: %s", AurieStatusToString(st));
			return false;
		}
		g_OriginalRegisterAll = reinterpret_cast<PFN_RegisterAll>(trampoline);
		char* base = (char*)GetModuleHandleW(nullptr);
		HostLog("mod storage: Function_Add at exe+0x%llX, Register_AllBuiltinFunctions at exe+0x%llX hooked",
			(unsigned long long)((char*)g_FunctionAdd - base), (unsigned long long)((char*)registerAll - base));
		return true;
	}
}
