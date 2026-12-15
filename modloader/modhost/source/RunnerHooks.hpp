// Runner hooks behind mod storage (docs/mod_storage.md): the GML built-ins and the
// save-path-mapper detour. Both are found by string (modloader/include/image_scan.hpp) and
// installed from ModHost's ModulePreinitialize, before the game reads data.win.
#pragma once
#include <Aurie/shared.hpp>
#include <cstdarg>

namespace modhost
{
	// ModHost's log (mods\modhost.log, defined in ModuleMain.cpp).
	void HostLog(const char* fmt, ...);

	// Detours Register_AllBuiltinFunctions so that modloader_config_path/_data_dir/_log_dir are
	// added with Function_Add right after the runner's own built-ins. Returns false (and logs)
	// when a routine is not found or the hook fails.
	bool InstallGmlBuiltins(Aurie::AurieModule* module);
	// True once the built-ins were added (after the runner read data.win).
	bool GmlBuiltinsRegistered();

	// Detours the save-path mapper so GML file functions reach mods\config\ and mods\data\.
	bool InstallSandboxHook(Aurie::AurieModule* module);
	bool SandboxHookActive();
}
