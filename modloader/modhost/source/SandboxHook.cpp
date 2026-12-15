// Save-path-mapper detour: lets GML file functions read and write <game>\mods\config\ and
// <game>\mods\data\ (docs/mod_storage.md, section 3).
//
// Every GML file function (file_text_*, ini_open, file_exists, directory_create, buffer_save,
// ...) first maps its path through one runner routine, int Map(char* out, int outSize,
// const char* path). It rewrites paths inside the game folder into the save area
// (%LOCALAPPDATA%\<game>\) and refuses most others. It is the only function that references
// "Error! not allowing file operation with filename '%s'.\n" (DELTARUNE and Dwarf Eats Mountain).
// The detour passes storage paths through unchanged, as the runner's own allow branch does
// (copy the full UTF-8 path, return 0); everything else goes to the original.
#include "RunnerHooks.hpp"
#include "Storage.hpp"
#include <image_scan.hpp>
#include <windows.h>
#include <string>

using namespace Aurie;

namespace
{
	using PFN_Map = int (*)(char* out, int outSize, const char* path);
	PFN_Map g_Original = nullptr;

	std::wstring Wide(const char* s)
	{
		int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
		if (n <= 1)
			return {};
		std::wstring w(n - 1, L'\0');
		MultiByteToWideChar(CP_UTF8, 0, s, -1, w.data(), n);
		return w;
	}

	int HkMap(char* out, int outSize, const char* path)
	{
		if (out && path && *path)
		{
			std::wstring in = Wide(path);
			wchar_t full[MAX_PATH * 2];
			DWORD n = in.empty() ? 0 : GetFullPathNameW(in.c_str(), MAX_PATH * 2, full, nullptr);
			if (n && n < MAX_PATH * 2 && modhost::storage::IsStoragePath(modhost::storage::ModsRoot(), std::wstring(full, n)))
			{
				// The callers pass 0x800-byte buffers; DELTARUNE's mapper ignores outSize.
				int cap = outSize > 0 ? outSize : 0x800;
				int m = WideCharToMultiByte(CP_UTF8, 0, full, (int)n, out, cap - 1, nullptr, nullptr);
				if (m > 0)
				{
					out[m] = 0;
					return 0;
				}
			}
		}
		return g_Original(out, outSize, path);
	}
}

namespace modhost
{
	bool SandboxHookActive() { return g_Original != nullptr; }

	bool InstallSandboxHook(AurieModule* module)
	{
		void* target = modloader::image::FunctionReferencing("Error! not allowing file operation with filename '%s'.\n");
		if (!target)
		{
			HostLog("mod storage: save-path mapper not found; GML cannot reach mods\\config or mods\\data");
			return false;
		}
		PVOID trampoline = nullptr;
		AurieStatus st = MmCreateHook(module, "SavePathMapper", target, reinterpret_cast<PVOID>(&HkMap), &trampoline);
		if (!AurieSuccess(st))
		{
			HostLog("mod storage: hooking the save-path mapper failed: %s", AurieStatusToString(st));
			return false;
		}
		g_Original = reinterpret_cast<PFN_Map>(trampoline);
		HostLog("mod storage: save-path mapper at exe+0x%llX hooked; GML file functions reach %ls\\config and \\data",
			(unsigned long long)((char*)target - (char*)GetModuleHandleW(nullptr)), storage::ModsRoot().c_str());
		return true;
	}
}
