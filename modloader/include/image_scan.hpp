// image_scan.hpp - find routines in the game executable by the strings and bytes they contain.
//
// Runner routines have no exports and move between builds, but many reference a unique debug
// or error string. FunctionReferencing(text) returns the start of the one function in .text
// whose code takes the address of that string with a RIP-relative LEA; FunctionReferencingSuffix
// does the same for a string that ends with `suffix` (source-file paths differ between runner
// builds). Both return nullptr when the string or the function is missing or ambiguous.
//
// Lower-level helpers for resolvers that combine several anchors (runner_file_io.hpp):
// FindPattern (IDA-style byte signature with ?? wildcards), StringsEndingWith, LeaSites,
// FunctionsOf, FunctionStart / ChunkOf (.pdata bounds), RelTarget (rel32 operands), RipLoads
// (globals a code range loads with `mov r64, [rip+disp]`) and IsStoredTo.
//
// Header-only, Win32 only, no YYToolkit dependency. Used by vm_hooks.hpp (VM_PushFrame),
// ModHost (Function_Add, Register_AllBuiltinFunctions, the save-path mapper) and
// runner_file_io.hpp (LooseMods: ReadEntireFile, its allocator, FileExists, the CCode list).
#pragma once
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <vector>

namespace modloader::image
{
	// Bounds of a section of the game executable. False (and an empty range) if it is missing.
	inline bool Section(const char* name, uint8_t*& lo, uint8_t*& hi)
	{
		auto base = (uint8_t*)GetModuleHandleW(nullptr);
		auto nt = (const IMAGE_NT_HEADERS64*)(base + ((const IMAGE_DOS_HEADER*)base)->e_lfanew);
		auto s = IMAGE_FIRST_SECTION(nt);
		for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, s++)
			if (!strncmp((const char*)s->Name, name, 8))
			{
				lo = base + s->VirtualAddress;
				hi = lo + s->Misc.VirtualSize;
				return true;
			}
		lo = hi = nullptr;
		return false;
	}

	inline bool InSection(const char* name, const void* p)
	{
		uint8_t *lo, *hi;
		return Section(name, lo, hi) && p >= lo && p < hi;
	}

	// Target of the rel32 operand at insn+dispOffset of an instruction insnLen bytes long
	// (E8 call: RelTarget(p, 1, 5); RIP-relative LEA/MOV with REX: RelTarget(p, 3, 7)).
	inline uint8_t* RelTarget(const uint8_t* insn, size_t dispOffset, size_t insnLen)
	{
		int32_t d;
		memcpy(&d, insn + dispOffset, 4);
		return (uint8_t*)insn + insnLen + d;
	}

	// The .pdata chunk containing p, [begin, end). False if p is not inside a function.
	inline bool ChunkOf(const void* p, uint8_t*& begin, uint8_t*& end)
	{
		DWORD64 image = 0;
		auto fe = RtlLookupFunctionEntry((DWORD64)p, &image, nullptr);
		if (!fe)
			return false;
		begin = (uint8_t*)(image + fe->BeginAddress);
		end = (uint8_t*)(image + fe->EndAddress);
		return true;
	}

	// Start of the function containing `p`, following chained unwind info (cold parts).
	inline void* FunctionStart(const void* p)
	{
		DWORD64 image = 0;
		auto fe = RtlLookupFunctionEntry((DWORD64)p, &image, nullptr);
		if (!fe)
			return nullptr;
		void* start = (void*)(image + fe->BeginAddress);
		auto ui = (const uint8_t*)(image + fe->UnwindData);
		while (ui[0] & (UNW_FLAG_CHAININFO << 3))
		{
			size_t codes = (ui[2] + 1) & ~1u;
			auto chained = (const RUNTIME_FUNCTION*)(ui + 4 + codes * 2);
			start = (void*)(image + chained->BeginAddress);
			ui = (const uint8_t*)(image + chained->UnwindData);
		}
		return start;
	}

	// NUL-terminated strings in .rdata equal to `text` (suffix=false) or ending with it.
	inline std::vector<const uint8_t*> Strings(const char* text, bool suffix)
	{
		std::vector<const uint8_t*> out;
		uint8_t *lo, *hi;
		if (!Section(".rdata", lo, hi))
			return out;
		size_t n = strlen(text) + 1;   // match the terminator too
		for (uint8_t* p = lo; p + n <= hi; p++)
		{
			if (*p != (uint8_t)text[0] || memcmp(p, text, n))
				continue;
			if (!suffix)
			{
				if (p == lo || p[-1] == 0)
					out.push_back(p);
				continue;
			}
			const uint8_t* start = p;
			while (start > lo && start[-1] != 0)
				start--;
			out.push_back(start);
		}
		return out;
	}
	inline std::vector<const uint8_t*> StringsEndingWith(const char* suffix) { return Strings(suffix, true); }

	// Sites in .text of `lea r64, [rip+disp]` (REX.W/REX.WR 8D, ModRM mod=00 rm=101) whose
	// target is one of `targets`.
	inline std::vector<uint8_t*> LeaSites(const std::vector<const uint8_t*>& targets)
	{
		std::vector<uint8_t*> out;
		uint8_t *lo, *hi;
		if (targets.empty() || !Section(".text", lo, hi))
			return out;
		for (uint8_t* p = lo; p + 7 <= hi; p++)
		{
			if ((p[0] != 0x48 && p[0] != 0x4C) || p[1] != 0x8D || (p[2] & 0xC7) != 0x05)
				continue;
			const uint8_t* t = RelTarget(p, 3, 7);
			for (const uint8_t* s : targets)
				if (t == s)
				{
					out.push_back(p);
					break;
				}
		}
		return out;
	}

	// Distinct functions (FunctionStart) containing one of `sites`, in site order.
	inline std::vector<void*> FunctionsOf(const std::vector<uint8_t*>& sites)
	{
		std::vector<void*> out;
		for (uint8_t* p : sites)
		{
			void* f = FunctionStart(p);
			bool seen = !f;
			for (void* g : out)
				seen |= g == f;
			if (!seen)
				out.push_back(f);
		}
		return out;
	}

	// IDA-style signature ("48 8B ?? 05") to bytes + mask. False if malformed or if the first
	// byte is a wildcard.
	inline bool ParsePattern(const char* sig, std::vector<uint8_t>& bytes, std::vector<bool>& mask)
	{
		auto hex = [](char c) -> int {
			return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
				c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
		};
		bytes.clear();
		mask.clear();
		for (const char* p = sig; *p;)
		{
			if (*p == ' ')
			{
				p++;
				continue;
			}
			if (*p == '?')
			{
				bytes.push_back(0);
				mask.push_back(false);
				p += p[1] == '?' ? 2 : 1;
				continue;
			}
			int h = hex(p[0]), l = p[1] ? hex(p[1]) : -1;
			if (h < 0 || l < 0)
				return false;
			bytes.push_back((uint8_t)(h << 4 | l));
			mask.push_back(true);
			p += 2;
		}
		return !bytes.empty() && mask[0];
	}

	// Every match of `sig` in the section (default .text). Empty on a malformed signature.
	inline std::vector<uint8_t*> FindPattern(const char* sig, const char* section = ".text")
	{
		std::vector<uint8_t*> out;
		std::vector<uint8_t> b;
		std::vector<bool> m;
		uint8_t *lo, *hi;
		if (!ParsePattern(sig, b, m) || !Section(section, lo, hi) || (size_t)(hi - lo) < b.size())
			return out;
		const size_t n = b.size();
		uint8_t* last = hi - n;
		for (uint8_t* p = lo; p <= last; p++)
		{
			p = (uint8_t*)memchr(p, b[0], (size_t)(last - p) + 1);
			if (!p)
				break;
			size_t i = 1;
			while (i < n && (!m[i] || p[i] == b[i]))
				i++;
			if (i == n)
				out.push_back(p);
		}
		return out;
	}

	// Globals in `section` that the code in [lo, hi) loads with `mov r64, [rip+disp]`
	// (REX.W/REX.WR 8B, ModRM mod=00 rm=101). Distinct, in code order.
	inline std::vector<uint8_t*> RipLoads(const uint8_t* lo, const uint8_t* hi, const char* section = ".data")
	{
		std::vector<uint8_t*> out;
		for (const uint8_t* p = lo; p + 7 <= hi; p++)
		{
			if ((p[0] != 0x48 && p[0] != 0x4C) || p[1] != 0x8B || (p[2] & 0xC7) != 0x05)
				continue;
			uint8_t* t = RelTarget(p, 3, 7);
			if (!InSection(section, t))
				continue;
			bool seen = false;
			for (uint8_t* g : out)
				seen |= g == t;
			if (!seen)
				out.push_back(t);
		}
		return out;
	}

	// True if code in .text stores a 64-bit register to `global` (`mov [rip+disp], r64`).
	inline bool IsStoredTo(const uint8_t* global)
	{
		uint8_t *lo, *hi;
		if (!Section(".text", lo, hi))
			return false;
		for (uint8_t* p = lo; p + 7 <= hi; p++)
			if ((p[0] == 0x48 || p[0] == 0x4C) && p[1] == 0x89 && (p[2] & 0xC7) == 0x05 && RelTarget(p, 3, 7) == global)
				return true;
		return false;
	}

	// The one function referencing the string `text` (exact, unique in .rdata).
	inline void* FunctionReferencing(const char* text)
	{
		auto s = Strings(text, false);
		if (s.size() != 1)
			return nullptr;
		auto f = FunctionsOf(LeaSites(s));
		return f.size() == 1 ? f[0] : nullptr;
	}

	// The one function referencing any string that ends with `suffix`.
	inline void* FunctionReferencingSuffix(const char* suffix)
	{
		auto f = FunctionsOf(LeaSites(StringsEndingWith(suffix)));
		return f.size() == 1 ? f[0] : nullptr;
	}
}
