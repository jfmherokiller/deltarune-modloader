// HelloPlugin - smallest ModHost plugin: reports what ModHost knows about it, reads one value
// from its config (mods\config\example.hello.ini), writes a file to its data folder
// (mods\data\example.hello\) and logs through ModHost. Ships with example/plugin.ini.
#include <YYToolkit/YYTK_Shared.hpp>
#include <modhost.hpp>
#include <windows.h>
#include <string>
using namespace Aurie;
using namespace YYTK;

static AurieModule* g_Module = nullptr;
static int g_Frames = 0;

static void FrameCallback(FWFrame&)
{
	if (++g_Frames == 300)
		modhost::Log(g_Module, "300 frames rendered");
}

EXPORTED AurieStatus ModuleInitialize(IN AurieModule* Module, IN const fs::path& ModulePath)
{
	UNREFERENCED_PARAMETER(ModulePath);
	g_Module = Module;
	modhost::ModHostInterface* host = modhost::Get();
	if (!host)
		return AURIE_MODULE_DEPENDENCY_NOT_RESOLVED;   // needs ModHost
	const modhost::PluginInfo* me = host->GetPluginInfo(Module);
	if (!me)
		return AURIE_MODULE_INITIALIZATION_FAILED;
	wchar_t greeting[256] = L"";
	GetPrivateProfileStringW(L"hello", L"greeting", L"hello (no config file)", greeting, 256, me->configPath);
	modhost::Log(Module, "%s %s on a %s runner; greeting from config: %ls; %zu plugin(s) loaded so far, counting this one",
		me->name, me->version, host->IsYYCRunner() ? "YYC" : "VM", greeting, host->GetPluginCount());
	// Data folder: ModHost 1.1+. Anything the plugin saves goes here, not into its own folder.
	if (modhost::HasStorage(host) && me->dataDir)
	{
		std::wstring file = std::wstring(me->dataDir) + L"last_run.txt";
		HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (h != INVALID_HANDLE_VALUE)
		{
			const char text[] = "HelloPlugin was here\r\n";
			DWORD written = 0;
			WriteFile(h, text, sizeof(text) - 1, &written, nullptr);
			CloseHandle(h);
			modhost::Log(Module, "wrote %ls", file.c_str());
		}
	}
	if (YYTKInterface* yytk = GetInterface())
		yytk->CreateCallback(Module, EVENT_FRAME, FrameCallback, 0);
	return AURIE_SUCCESS;
}
