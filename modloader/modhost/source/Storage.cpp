// Mod storage rules and folders; see Storage.hpp.
#include "Storage.hpp"
#include <array>
#include <cwctype>

namespace modhost::storage
{
	namespace
	{
		bool IdChar(wchar_t c)
		{
			return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') ||
				c == L'.' || c == L'_' || c == L' ' || c == L'-';
		}

		bool IsDeviceName(std::wstring_view id)
		{
			// The part before the first dot names the device ("nul.txt" is NUL too).
			std::wstring stem(id.substr(0, id.find(L'.')));
			while (!stem.empty() && stem.back() == L' ')
				stem.pop_back();
			for (auto& c : stem)
				c = (wchar_t)towupper(c);
			static const std::array<const wchar_t*, 6> fixed = { L"CON", L"PRN", L"AUX", L"NUL", L"CONIN$", L"CONOUT$" };
			for (const wchar_t* d : fixed)
				if (stem == d)
					return true;
			return stem.size() == 4 && (stem.starts_with(L"COM") || stem.starts_with(L"LPT")) &&
				stem[3] >= L'0' && stem[3] <= L'9';
		}

		template <class Str>
		bool ValidName(const Str& id)
		{
			if (id.empty() || id.size() > 64)
				return false;
			for (auto c : id)
				if (!IdChar((wchar_t)(unsigned char)c) || (unsigned)c > 0x7F)
					return false;
			if (id.front() == '.' || id.front() == ' ' || id.back() == '.' || id.back() == ' ')
				return false;   // also rejects "." and ".."
			std::wstring w(id.begin(), id.end());
			return !IsDeviceName(w);
		}

		std::wstring Lower(std::wstring_view s)
		{
			std::wstring out(s);
			for (auto& c : out)
				c = (wchar_t)towlower(c);
			return out;
		}
	}

	bool IsValidModId(std::string_view id) { return ValidName(id); }

	std::wstring BuildPath(const std::wstring& modsRoot, std::string_view id, Kind kind)
	{
		if (!IsValidModId(id) || modsRoot.empty())
			return {};
		std::wstring wid(id.begin(), id.end());   // ASCII
		switch (kind)
		{
		case Kind::Config: return modsRoot + L"\\config\\" + wid + L".ini";
		case Kind::Data:   return modsRoot + L"\\data\\" + wid + L"\\";
		case Kind::Logs:   return modsRoot + L"\\data\\" + wid + L"\\logs\\";
		}
		return {};
	}

	bool IsStoragePath(const std::wstring& modsRoot, const std::wstring& fullPath)
	{
		if (modsRoot.empty())
			return false;
		std::wstring path = Lower(fullPath), root = Lower(modsRoot);
		std::wstring rest;
		for (const wchar_t* folder : { L"\\config\\", L"\\data\\" })
		{
			std::wstring prefix = root + folder;
			if (path.size() > prefix.size() && path.compare(0, prefix.size(), prefix) == 0)
			{
				rest = fullPath.substr(prefix.size());
				break;
			}
		}
		if (rest.empty() || rest.find_first_of(L":/") != std::wstring::npos)
			return false;
		// Every segment must be a plain name; the first one is the mod id (or "<id>.ini").
		size_t start = 0;
		bool first = true;
		while (start <= rest.size())
		{
			size_t end = rest.find(L'\\', start);
			std::wstring_view seg(rest.data() + start, (end == std::wstring::npos ? rest.size() : end) - start);
			if (seg.empty())
				return end == std::wstring::npos && !first;   // only a trailing backslash may be empty
			if (seg == L"." || seg == L"..")
				return false;
			if (first && !ValidName(seg))
				return false;
			first = false;
			if (end == std::wstring::npos)
				break;
			start = end + 1;
		}
		return true;
	}
}

#ifdef _WIN32
#include <windows.h>
#include <map>
#include <mutex>

namespace modhost::storage
{
	namespace
	{
		std::string Utf8(const std::wstring& w)
		{
			if (w.empty())
				return {};
			int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
			std::string s(n, '\0');
			WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
			return s;
		}

		bool EnsureDir(const std::wstring& dir)
		{
			if (CreateDirectoryW(dir.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS)
				return (GetFileAttributesW(dir.c_str()) & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
					GetFileAttributesW(dir.c_str()) != INVALID_FILE_ATTRIBUTES;
			return false;
		}

		// Creates every folder of `path` below the mods root (the root itself must exist).
		bool EnsureDirs(const std::wstring& root, const std::wstring& path)
		{
			for (size_t i = path.find(L'\\', root.size() + 1); i != std::wstring::npos; i = path.find(L'\\', i + 1))
				if (!EnsureDir(path.substr(0, i)))
					return false;
			return true;
		}

		std::mutex g_Lock;
		std::map<std::pair<std::string, int>, Entry> g_Cache;   // map nodes: stable addresses
	}

	const std::wstring& ModsRoot()
	{
		static const std::wstring root = [] {
			wchar_t exe[MAX_PATH * 2];
			DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
			std::wstring dir(exe, n);
			dir = dir.substr(0, dir.find_last_of(L"\\/"));
			wchar_t full[MAX_PATH * 2];
			DWORD m = GetFullPathNameW((dir + L"\\mods").c_str(), MAX_PATH * 2, full, nullptr);
			return m && m < MAX_PATH * 2 ? std::wstring(full, m) : dir + L"\\mods";
		}();
		return root;
	}

	const Entry* Get(std::string_view id, Kind kind)
	{
		std::lock_guard lock(g_Lock);
		auto key = std::make_pair(std::string(id), (int)kind);
		if (auto it = g_Cache.find(key); it != g_Cache.end())
			return &it->second;
		const std::wstring& root = ModsRoot();
		std::wstring path = BuildPath(root, id, kind);
		if (path.empty() || !EnsureDir(root) || !EnsureDirs(root, path))
			return nullptr;
		Entry& e = g_Cache[key];
		e.wide = path;
		e.utf8 = Utf8(path);
		return &e;
	}

	std::string MigrateOldConfig(const std::wstring& oldPath, const std::wstring& newPath)
	{
		if (GetFileAttributesW(oldPath.c_str()) == INVALID_FILE_ATTRIBUTES)
			return {};
		if (GetFileAttributesW(newPath.c_str()) != INVALID_FILE_ATTRIBUTES)
			return "both " + Utf8(oldPath) + " and " + Utf8(newPath) + " exist; using the new one, the old one is ignored";
		if (MoveFileExW(oldPath.c_str(), newPath.c_str(), MOVEFILE_COPY_ALLOWED))
			return "moved " + Utf8(oldPath) + " to " + Utf8(newPath);
		return "could not move " + Utf8(oldPath) + " to " + Utf8(newPath) + " (error " + std::to_string(GetLastError()) + ")";
	}
}
#endif
