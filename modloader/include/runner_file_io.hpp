// runner_file_io.hpp - find the GameMaker runner's file-read path at run time, no fixed RVAs.
//
// Resolves, in the running game executable (VM and YYC runners alike; RE/11_file_io.md):
//   ReadEntireFile(path_utf8, u32* size) -> runner-allocated, NUL-terminated buffer | NULL
//       two independent anchors that must agree:
//       - byte signature kSigReadEntireFile at function + kSigReadEntireFileOffset (no rel32);
//       - the only function that takes the address of a .rdata string ending in
//         kLoadSaveSource and whose code contains kMarkerUtf8 and kMarkerSetvbuf.
//   GmAlloc: the E8 call right after ReadEntireFile's `lea rdx, <LoadSave.cpp>` (allocator
//       prologues differ between runners, so it is never matched by bytes).
//   Read wrappers (kSigReadWrapper): converter call at +0x2B, ReadEntireFile call at +0x38.
//       The converter that references kSandboxMapperString is the sandbox (save area) one,
//       the other the bundle (program folder) one.
//   RunnerLoadGame: the only function referencing kRunnerLoadGameString (loads data.win).
//   Exists wrappers (kSigExistsWrapper): converter call at +0x26, FileExists(abs path) call
//       at +0x30. ExistsBundle is the one using the bundle converter that RunnerLoadGame
//       calls; ExistsSandbox uses the sandbox converter and the same FileExists.
//   CCode list head: the one .data global that a function referencing kCodeListString loads
//       with `mov r64, [rip+x]` and that some code also stores to (the CCode constructor).
//
// The signatures and strings below are the single source for tools/file_io_sigs.py too, which
// reads them from this file: keep each one a `constexpr char kName[] = "...";` (or
// `constexpr int kName = ...;`) on one line.
//
// Header-only, Win32 only, no YYToolkit dependency; built on image_scan.hpp.
#pragma once
#include <image_scan.hpp>
#include <cstdio>
#include <string>

namespace modloader::runner
{
	// --- signatures and anchors (also parsed by tools/file_io_sigs.py)
	constexpr char kSigReadEntireFile[] = "48 8B F2 C7 44 24 28 00 00 00 00 48 8B F9 48 C7 44 24 20 00 00 00 00 4C 8B C1 33 D2 B9 E9 FD 00 00 41 B9 FF FF FF FF FF 15";
	constexpr int kSigReadEntireFileOffset = 0x25;   // the signature starts at function + 0x25
	constexpr char kLoadSaveSource[] = "\\Files\\IO\\Win32\\LoadSave.cpp";
	constexpr char kMarkerUtf8[] = "B9 E9 FD 00 00";             // mov ecx, CP_UTF8
	constexpr char kMarkerSetvbuf[] = "41 B9 00 80 00 00";       // mov r9d, 8000h (setvbuf size)
	constexpr char kSigReadWrapper[] = "40 53 48 81 EC 30 08 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 20 08 00 00 48 8B DA 4C 8B C1 BA 00 08 00 00 48 8D 4C 24 20 E8 ?? ?? ?? ?? 48 8B D3 48 8D 4C 24 20 E8 ?? ?? ?? ??";
	constexpr int kReadWrapperConvCall = 0x2B, kReadWrapperReadCall = 0x38;
	constexpr char kSigExistsWrapper[] = "48 81 EC 38 08 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 20 08 00 00 4C 8B C1 BA 00 08 00 00 48 8D 4C 24 20 E8 ?? ?? ?? ?? 48 8D 4C 24 20 E8 ?? ?? ?? ??";
	constexpr int kExistsWrapperConvCall = 0x26, kExistsWrapperInnerCall = 0x30;
	constexpr char kSandboxMapperString[] = "Error! not allowing file operation with filename '%s'.\n";
	constexpr char kRunnerLoadGameString[] = "not in bundle";
	constexpr char kCodeListString[] = "%d code buffers added (%d)\n";

	// --- function types
	using PFN_ReadEntireFile = void* (*)(const char* path, unsigned int* size);
	using PFN_GmAlloc = void* (*)(size_t size, const char* file, int line, bool clear);
	using PFN_FileExists = bool (*)(const char* absPath);

	struct FileIo
	{
		void* readEntireFile = nullptr;
		void* gmAlloc = nullptr;
		void* bundleConverter = nullptr;
		void* sandboxConverter = nullptr;
		void* runnerLoadGame = nullptr;
		void* existsBundle = nullptr;
		void* existsSandbox = nullptr;
		void* fileExists = nullptr;      // FileExists(absolute path), called by both exists wrappers
		std::string readWhy, allocWhy, existsWhy;   // why a part is missing (empty when found)
	};

	namespace detail
	{
		inline bool Contains(const uint8_t* lo, const uint8_t* hi, const char* sig)
		{
			std::vector<uint8_t> b;
			std::vector<bool> m;
			if (!image::ParsePattern(sig, b, m) || (size_t)(hi - lo) < b.size())
				return false;
			for (const uint8_t* p = lo; p + b.size() <= hi; p++)
			{
				size_t i = 0;
				while (i < b.size() && (!m[i] || p[i] == b[i]))
					i++;
				if (i == b.size())
					return true;
			}
			return false;
		}

		inline uint8_t* Call(const uint8_t* site) { return site[0] == 0xE8 ? image::RelTarget(site, 1, 5) : nullptr; }

		// True if some E8 call in .text that targets `fn` sits inside function `caller`.
		inline bool Calls(void* caller, void* fn)
		{
			uint8_t *lo, *hi;
			if (!image::Section(".text", lo, hi))
				return false;
			for (uint8_t* p = lo; p + 5 <= hi; p++)
				if (*p == 0xE8 && image::RelTarget(p, 1, 5) == fn && image::FunctionStart(p) == caller)
					return true;
			return false;
		}
	}

	inline FileIo ResolveFileIo()
	{
		using namespace image;
		FileIo r;

		// ReadEntireFile: byte signature
		auto hits = FindPattern(kSigReadEntireFile);
		void* bySig = hits.size() == 1 ? hits[0] - kSigReadEntireFileOffset : nullptr;
		if (bySig && FunctionStart(hits[0]) != bySig)
			bySig = nullptr;

		// ReadEntireFile: string anchor + body markers
		auto loadSave = StringsEndingWith(kLoadSaveSource);
		auto sites = LeaSites(loadSave);
		std::vector<uint8_t*> marked;
		for (uint8_t* s : sites)
		{
			uint8_t *b, *e;
			if (ChunkOf(s, b, e) && detail::Contains(b, e, kMarkerUtf8) && detail::Contains(b, e, kMarkerSetvbuf))
				marked.push_back(s);
		}
		auto byString = FunctionsOf(marked);
		if (byString.size() == 1 && byString[0] == bySig)
			r.readEntireFile = bySig;
		else
			r.readWhy = "signature hits " + std::to_string(hits.size()) + ", LoadSave.cpp referrers " +
				std::to_string(byString.size()) + (bySig && byString.size() == 1 ? " (they disagree)" : "");
		if (!r.readEntireFile)
		{
			r.allocWhy = r.existsWhy = "needs ReadEntireFile";
			return r;
		}

		// GmAlloc: first E8 after ReadEntireFile's `lea rdx, <LoadSave.cpp>`
		for (uint8_t* s : marked)
		{
			if (FunctionStart(s) != r.readEntireFile)
				continue;
			for (uint8_t* k = s + 7; k < s + 40; k++)
				if (*k == 0xE8)
				{
					uint8_t* t = detail::Call(k);
					if (FunctionStart(t) == t)
						r.gmAlloc = t;
					break;
				}
			break;
		}
		if (!r.gmAlloc)
			r.allocWhy = "no call after ReadEntireFile's LoadSave.cpp reference";

		// Read wrappers -> converters
		void* mapper = FunctionReferencing(kSandboxMapperString);
		int wrappers = 0;
		for (uint8_t* w : FindPattern(kSigReadWrapper))
		{
			if (detail::Call(w + kReadWrapperReadCall) != r.readEntireFile)
				continue;
			wrappers++;
			void* conv = detail::Call(w + kReadWrapperConvCall);
			void*& slot = conv == mapper ? r.sandboxConverter : r.bundleConverter;
			if (slot && slot != conv)
			{
				r.existsWhy = "read wrappers disagree on the converters";
				return r;
			}
			slot = conv;
		}
		if (!r.bundleConverter || !r.sandboxConverter)
		{
			r.existsWhy = "read wrappers: " + std::to_string(wrappers) + " found, bundle converter " +
				(r.bundleConverter ? "ok" : "missing") + ", sandbox converter " + (r.sandboxConverter ? "ok" : "missing");
			return r;
		}

		// Exists wrappers -> FileExists
		r.runnerLoadGame = FunctionReferencing(kRunnerLoadGameString);
		if (!r.runnerLoadGame)
		{
			r.existsWhy = "RunnerLoadGame (\"not in bundle\") not found";
			return r;
		}
		auto existsHits = FindPattern(kSigExistsWrapper);
		for (uint8_t* w : existsHits)
			if (detail::Call(w + kExistsWrapperConvCall) == r.bundleConverter && detail::Calls(r.runnerLoadGame, w))
			{
				if (r.existsBundle)
				{
					r.existsWhy = "several bundle exists checks called from RunnerLoadGame";
					return r;
				}
				r.existsBundle = w;
				r.fileExists = detail::Call(w + kExistsWrapperInnerCall);
			}
		if (!r.existsBundle)
		{
			r.existsWhy = "bundle exists check not found";
			r.fileExists = nullptr;
			return r;
		}
		for (uint8_t* w : existsHits)
			if (detail::Call(w + kExistsWrapperConvCall) == r.sandboxConverter &&
				detail::Call(w + kExistsWrapperInnerCall) == r.fileExists)
				r.existsSandbox = w;
		if (!r.existsSandbox || FunctionStart(r.fileExists) != r.fileExists)
		{
			r.existsWhy = "sandbox exists check does not share FileExists";
			r.fileExists = nullptr;
		}
		return r;
	}

	// Address of the runner's CCode* list head, or nullptr (why says why). The list is filled
	// when data.win is loaded; check the first node before trusting it.
	inline void** ResolveCodeListHead(std::string& why)
	{
		using namespace image;
		auto strings = Strings(kCodeListString, false);
		if (strings.size() != 1)
		{
			why = "anchor string not found";
			return nullptr;
		}
		std::vector<uint8_t*> stored;
		for (void* f : FunctionsOf(LeaSites(strings)))
		{
			uint8_t *b, *e;
			if (!ChunkOf(f, b, e))
				continue;
			for (uint8_t* g : RipLoads(b, e))
			{
				bool seen = false;
				for (uint8_t* s : stored)
					seen |= s == g;
				if (!seen && IsStoredTo(g))
					stored.push_back(g);
			}
		}
		if (stored.size() != 1)
		{
			why = std::to_string(stored.size()) + " candidate globals";
			return nullptr;
		}
		return (void**)stored[0];
	}
}
