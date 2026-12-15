// modhost.hpp - the interface ModHost offers to the plugins it loads (and to other tools).
//
// ModHost (modloader/modhost) is an Aurie module in mods/aurie. It loads plugins from
// mods/plugins/<folder>/ according to each folder's plugin.ini (see modhost/README.md), in
// dependency order, skipping plugins made for another runner type or another game.
//
//   auto* host = modhost::Get();                       // nullptr if ModHost is not installed
//   const modhost::PluginInfo* me = host ? host->GetPluginInfo(Module) : nullptr;
//   modhost::Log(Module, "loaded, config at %ls", me->configPath);
//
// Mod storage (docs/mod_storage.md, like BepInEx's config\ folder): settings go to
// mods\config\<id>.ini (configPath), anything else the plugin saves to mods\data\<id>\ (dataDir),
// never to the plugin's own folder, which an update replaces. dataDir needs ModHost 1.1
// (QueryVersion); check `me->dataDir` only after that.
//
// Header-only; needs the Aurie shared header (YYToolkit plugins already include it).
#pragma once
#include <Aurie/shared.hpp>
#include <cstdarg>
#include <cstdio>

namespace modhost
{
	constexpr const char* InterfaceName = "ModHost";

	struct PluginInfo
	{
		const char* id;
		const char* name;
		const char* version;
		const wchar_t* folder;       // mods\plugins\<folder>, absolute
		const wchar_t* configPath;   // mods\config\<id>.ini, absolute; may not exist yet. ModHost 1.0
		                             // used <folder>\config.ini and moves it here once.
		// ModHost 1.1+ (appended): mods\data\<id>\, absolute, with a trailing backslash; created
		// at plugin load. Read it only if QueryVersion reports 1.1 or later.
		const wchar_t* dataDir;
	};

	struct ModHostInterface : Aurie::AurieInterfaceBase
	{
		// The plugin that `module` belongs to, or nullptr if ModHost did not load it.
		// Valid from the plugin's ModulePreinitialize on.
		virtual const PluginInfo* GetPluginInfo(Aurie::AurieModule* module) = 0;
		// Appends a line to mods\modhost.log, prefixed with the plugin id, and to aurie.log.
		virtual void Log(Aurie::AurieModule* module, const char* message) = 0;
		// From the GML built-in code_is_compiled().
		virtual bool IsYYCRunner() = 0;
		// Loaded plugins, in load order.
		virtual size_t GetPluginCount() = 0;
		virtual const PluginInfo* GetPlugin(size_t index) = 0;
		// ModHost 1.1+ (appended). The same paths and id rules as the GML built-ins
		// modloader_config_path / modloader_data_dir, for any mod id (e.g. a GML mod's folder
		// name). The data folder is created; the config file is not. nullptr for an invalid id.
		// The returned strings stay valid for the process lifetime.
		virtual const wchar_t* GetConfigPath(const char* modId) = 0;
		virtual const wchar_t* GetDataDir(const char* modId) = 0;
	};

	// True if the installed ModHost has the 1.1 additions (PluginInfo::dataDir, GetConfigPath, GetDataDir).
	inline bool HasStorage(ModHostInterface* host)
	{
		short major = 0, minor = 0, patch = 0;
		if (host)
			host->QueryVersion(major, minor, patch);
		return major > 1 || (major == 1 && minor >= 1);
	}

	inline ModHostInterface* Get()
	{
		Aurie::AurieInterfaceBase* i = nullptr;
		if (!Aurie::AurieSuccess(Aurie::ObGetInterface(InterfaceName, i)))
			return nullptr;
		return static_cast<ModHostInterface*>(i);
	}

	inline void Log(Aurie::AurieModule* module, const char* fmt, ...)
	{
		ModHostInterface* host = Get();
		if (!host)
			return;
		char buf[2048];
		va_list va;
		va_start(va, fmt);
		vsnprintf(buf, sizeof(buf), fmt, va);
		va_end(va);
		host->Log(module, buf);
	}
}
