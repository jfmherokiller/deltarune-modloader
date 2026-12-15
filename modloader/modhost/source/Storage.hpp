// Mod storage (ROADMAP 47, docs/mod_storage.md): the BepInEx-style per-mod folders
//
//   <game>\mods\config\<ModId>.ini        settings
//   <game>\mods\data\<ModId>\             anything else a mod saves
//   <game>\mods\data\<ModId>\logs\        logs, transcripts
//
// The rules (valid ids, path building, which full paths the sandbox detour lets through) are
// plain C++ with no Win32/Aurie dependency, so tests/storage.cpp checks them on any host. The
// Win32 half (mods root from the exe path, folder creation, the per-id cache that hands out
// stable pointers) is in Storage.cpp under _WIN32.
#pragma once
#include <string>
#include <string_view>

namespace modhost::storage
{
	// 1-64 chars of [A-Za-z0-9._ -]; not "." or ".."; no leading/trailing dot or space; not a
	// Windows device name (CON, NUL, COM1, ...; also with an extension, "nul.txt"). So an id
	// never contains "..", a slash, a backslash or a drive letter.
	bool IsValidModId(std::string_view id);

	enum class Kind { Config, Data, Logs };

	// `modsRoot` is the absolute <game>\mods folder, without a trailing backslash. Returns
	// "<modsRoot>\config\<id>.ini", "<modsRoot>\data\<id>\" or "<modsRoot>\data\<id>\logs\",
	// or "" for an invalid id. Ids are ASCII, so the result needs no code-page conversion.
	std::wstring BuildPath(const std::wstring& modsRoot, std::string_view id, Kind kind);

	// True if `fullPath` (already through GetFullPathNameW: absolute, backslashes, no "."/".."
	// segments) lies inside <modsRoot>\config\ or <modsRoot>\data\ (case-insensitive) and the
	// first name under that folder is a valid mod id, e.g. config\<id>.ini or data\<id>\x.txt.
	// Rejects the folders themselves, anything with ':' after the root (alternate data streams),
	// '/', and leftover "." / ".." / empty segments.
	bool IsStoragePath(const std::wstring& modsRoot, const std::wstring& fullPath);

#ifdef _WIN32
	// <game>\mods, from the exe path, canonical (GetFullPathNameW). Computed once.
	const std::wstring& ModsRoot();

	// One mod's folders. Pointers returned by Get stay valid for the process lifetime.
	struct Entry
	{
		std::wstring wide;   // BuildPath result
		std::string utf8;
	};

	// Builds the path for `id`, creates the folders it needs (mods\config, or mods\data\<id>
	// [\logs]) and caches it. nullptr for an invalid id or when a folder cannot be created.
	// Thread-safe.
	const Entry* Get(std::string_view id, Kind kind);

	// Moves a native plugin's old <plugin folder>\config.ini to mods\config\<id>.ini once.
	// Returns a line for the log, or "" when there was nothing to do.
	std::string MigrateOldConfig(const std::wstring& oldPath, const std::wstring& newPath);
#endif
}
