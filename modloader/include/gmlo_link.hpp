// gmlo_link.hpp - runtime linker for GML linkable objects (.gmlo), VM and YYC runners.
//
// compiler/GmlObjectCompiler turns GML into a .gmlo: Underanalyzer bytecode whose reference
// operands are left open, plus a relocation table (var / func / string, by name). This header
// does at run time what the runner's loader does to the CODE chunk (compiler/RUNTIME_COMPILER.md,
// "Load-time operand fixup"), but against the live runner instead of data.win:
//   var     operand = (reference-type bits) | id. Built-ins: YYTK GetBuiltinVariableIndex.
//           Everything else (self/global/local): YYTK GetVariableSlot, which is the runner's
//           find-or-allocate on its one variable-name table (Code_Variable_FindAlloc_Slot_From_Name).
//   func    operand = GetNamedRoutineIndex (built-in index, or 100000 + script index).
//   string  operand = index into the runner's string table. Strings the game already has keep
//           their index; new ones are appended (RunnerStrings below).
// On YYC one more rewrite is needed: a call.i to a compiled script faults (the VM expects the
// script's CCode to hold bytecode), so the call is lowered to script_execute(<id>, args...).
// Functions the object declares (child entries, GMLO 2) each become a new runner script
// (RunnerScripts below) whose CCode shares the object's buffer.
// The linked code is wrapped in a hand-built CCode/VMBuffer and run through YYTK
// ExecuteCodeObject (the runner's own Code_Execute).
//
// Most callers want gml_runtime.hpp (gmlrt), which adds the in-process compiler and one
// CompileAndRun entry point on top of this linker.
//
// Everything runs on the game thread (from a YYTK callback). Linked code objects are never
// freed: VMBuffer::Prepare caches the threaded form of a buffer keyed by its bytecode address,
// so freeing a buffer and getting the same address back would run stale code. Link once, run
// many times.
#pragma once
#include <YYToolkit/YYTK_Shared.hpp>
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <new>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gmlo
{
	using namespace Aurie;
	using namespace YYTK;

	struct Reloc
	{
		uint32_t offset = 0;      // byte offset of the instruction; its operand word is offset + 4
		std::string kind;         // "var", "func", "string"
		std::string name;         // variable / function name, or the string's content
		int instType = 0;         // var: compile-time instance type (-1 self, -5 global, -6 built-in, -7 local)
	};

	// A function the snippet declares (`function`, constructor, static/anonymous method): a child
	// code entry inside the parent's buffer. The linker gives it a new runner script.
	struct Child
	{
		std::string name;         // gml_Script_<name>; func relocations to it get the new script id
		uint32_t offset = 0;      // byte offset of its entry in the parent's code
		uint32_t locals = 0, args = 0;
		bool constructor = false;
	};

	struct Object
	{
		std::string name;
		uint32_t locals = 0, args = 0;
		std::vector<uint32_t> code;
		std::vector<Reloc> relocs;
		std::vector<Child> children;
	};

	inline std::string Unescape(const std::string& s)
	{
		std::string o;
		for (size_t i = 0; i < s.size(); i++)
		{
			if (s[i] != '\\' || i + 1 == s.size()) { o += s[i]; continue; }
			char c = s[++i];
			o += c == 'n' ? '\n' : c == 'r' ? '\r' : c == 't' ? '\t' : c;
		}
		return o;
	}

	// Parses the text form written by GmlObjectCompiler (GmlObject.ToText).
	inline bool Parse(const std::string& text, Object& obj, std::string& err)
	{
		size_t pos = 0;
		bool header = false, end = false;
		while (pos < text.size() && !end)
		{
			size_t nl = text.find('\n', pos);
			std::string line = text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
			pos = nl == std::string::npos ? text.size() : nl + 1;
			if (!line.empty() && line.back() == '\r') line.pop_back();
			if (line.empty()) continue;
			size_t sp = line.find(' ');
			std::string key = line.substr(0, sp), rest = sp == std::string::npos ? "" : line.substr(sp + 1);
			if (key == "GMLO") { header = rest == "1" || rest == "2"; if (!header) { err = "unsupported GMLO version " + rest; return false; } }
			else if (!header) { err = "missing GMLO header"; return false; }
			else if (key == "name") obj.name = rest;
			else if (key == "locals") obj.locals = (uint32_t)strtoul(rest.c_str(), nullptr, 10);
			else if (key == "args") obj.args = (uint32_t)strtoul(rest.c_str(), nullptr, 10);
			else if (key == "code")
			{
				const char* p = rest.c_str();
				char* e = nullptr;
				for (;;)
				{
					while (*p == ' ') p++;
					if (!*p) break;
					obj.code.push_back((uint32_t)strtoul(p, &e, 16));
					if (e == p) { err = "bad code word"; return false; }
					p = e;
				}
			}
			else if (key == "reloc")
			{
				// reloc <offset> var <inst type> <name> | reloc <offset> func <name> | reloc <offset> string <escaped text>
				Reloc r;
				size_t a = rest.find(' '), b = a == std::string::npos ? a : rest.find(' ', a + 1);
				if (b == std::string::npos) { err = "bad reloc: " + line; return false; }
				r.offset = (uint32_t)strtoul(rest.c_str(), nullptr, 10);
				r.kind = rest.substr(a + 1, b - a - 1);
				std::string tail = rest.substr(b + 1);
				if (r.kind == "var")
				{
					size_t c = tail.find(' ');
					if (c == std::string::npos) { err = "bad var reloc: " + line; return false; }
					r.instType = atoi(tail.substr(0, c).c_str());
					r.name = tail.substr(c + 1);
				}
				else if (r.kind == "func" || r.kind == "string") r.name = Unescape(tail);
				else { err = "unknown reloc kind " + r.kind; return false; }
				obj.relocs.push_back(r);
			}
			else if (key == "child")
			{
				// child <offset> <locals> <args> <constructor 0|1> <name> (GMLO 2)
				Child c;
				char name[512] = {};
				unsigned ctor = 0;
				if (sscanf(rest.c_str(), "%u %u %u %u %511s", &c.offset, &c.locals, &c.args, &ctor, name) != 5)
				{ err = "bad child: " + line; return false; }
				c.constructor = ctor != 0;
				c.name = name;
				obj.children.push_back(c);
			}
			else if (key == "end") end = true;
			// other keys (local, strings, ...) are informational
		}
		if (!end) { err = "missing end"; return false; }
		for (auto& r : obj.relocs)
			if (r.offset % 4 || r.offset / 4 + 1 >= obj.code.size()) { err = "reloc outside code"; return false; }
		for (auto& c : obj.children)
			if (c.offset % 4 || c.offset / 4 >= obj.code.size()) { err = "child outside code: " + c.name; return false; }
		return true;
	}

	// ---- bytecode helpers (bytecode 15+ encoding) -------------------------------------------

	constexpr uint8_t kOpCall = 0xD9, kOpPush = 0xC0;
	constexpr uint32_t kTypeInt32 = 2, kTypeString = 6;
	constexpr uint32_t kPushI32 = 0xC0020000;   // push.i <imm32>
	constexpr uint32_t kConvIV = 0x07520000;    // conv.i.v
	constexpr uint32_t kConvSV = 0x07560000;    // conv.s.v
	constexpr uint32_t kRetV = 0x9C050000;      // ret.v
	constexpr int kScriptIdBase = 100000;

	// Operand size per data type, the runner's own table (VMBuffer::Prepare).
	inline uint32_t InstrWords(uint32_t w)
	{
		static const uint8_t size[16] = { 8, 4, 4, 8, 4, 4, 4, 4, 0, 0, 0, 0, 0, 0, 0, 0 };
		return 1 + ((w & 0x40000000) ? size[(w >> 16) & 0xF] / 4 : 0);
	}

	inline bool IsBranch(uint32_t w)
	{
		uint8_t op = (uint8_t)(w >> 24);
		return op == 0xB6 || op == 0xB7 || op == 0xB8 || op == 0xBA || op == 0xBB;
	}

	// pushref (GMS 2024+): extended opcode -11 (0xFFF5) under opcode 0xFF. Its operand is
	// (asset type << 24) | id; the runner makes a reference value of it (a script reference is
	// what callv and method() accept), so only the low 24 bits are linked.
	inline bool IsPushRef(uint32_t w) { return (w >> 24) == 0xFF && (w & 0xFFFF) == 0xFFF5; }

	inline int32_t BranchWords(uint32_t w)   // 23-bit signed word offset
	{
		int32_t o = (int32_t)(w & 0x7FFFFF);
		return (w & 0x400000) ? o - 0x800000 : o;
	}

	// ---- reading the runner's memory by value -------------------------------------------------

	// VirtualQuery-backed "is [addr, addr+len) readable", caching the last region: the table
	// searches below test every qword of the exe's data sections, and most are not pointers.
	class ReadableCache
	{
	public:
		bool operator()(uint64_t addr, size_t len)
		{
			if (addr < 0x10000 || addr > 0x7FFFFFFF0000ull) return false;
			if (addr < m_Lo || addr >= m_Hi)
			{
				MEMORY_BASIC_INFORMATION mbi;
				if (!VirtualQuery((void*)addr, &mbi, sizeof(mbi))) return false;
				m_Lo = (uint64_t)mbi.BaseAddress;
				m_Hi = m_Lo + mbi.RegionSize;
				m_Ok = mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) &&
					(mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE));
			}
			return m_Ok && addr + len <= m_Hi;
		}
		bool operator()(const void* addr, size_t len) { return (*this)((uint64_t)addr, len); }

	private:
		uint64_t m_Lo = 0, m_Hi = 0;
		bool m_Ok = false;
	};

	// The writable, non-executable sections of the game exe, as qword ranges.
	inline std::vector<std::pair<uint64_t*, uint64_t*>> ExeDataSections()
	{
		std::vector<std::pair<uint64_t*, uint64_t*>> data;
		HMODULE exe = GetModuleHandleW(nullptr);
		auto* nt = (IMAGE_NT_HEADERS64*)((uint8_t*)exe + ((IMAGE_DOS_HEADER*)exe)->e_lfanew);
		auto* sec = IMAGE_FIRST_SECTION(nt);
		for (int i = 0; i < nt->FileHeader.NumberOfSections; i++)
			if ((sec[i].Characteristics & IMAGE_SCN_MEM_WRITE) && !(sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE))
			{
				auto* b = (uint64_t*)((uint8_t*)exe + sec[i].VirtualAddress);
				data.push_back({ b, b + sec[i].Misc.VirtualSize / 8 });
			}
		return data;
	}

	// ---- the runner's string table ------------------------------------------------------------
	//
	// push.s <i> reads a uint32 table: chars = image + table[i] + 4, where image is the loaded
	// data.win (FORM header at offset 0) and table[i] is the file offset of STRG entry i (its
	// length prefix). Both pointers live in the runner's .data; they are found by value, not by
	// address: the image pointer is the one whose target starts with a FORM header, the table
	// pointer the one whose target holds STRG's offsets. New strings are appended by moving the
	// table to a bigger copy; their text is placed less than 4 GB above the image, because the
	// table entries are 32-bit offsets from it.
	class RunnerStrings
	{
	public:
		std::string error;

		bool Ready() const { return m_TableSlot != nullptr; }
		uint32_t Count() const { return m_Count; }
		const void* Image() const { return m_Image; }
		uint32_t** TableSlot() const { return m_TableSlot; }

		bool Discover()
		{
			if (m_TableSlot) return true;
			auto data = ExeDataSections();   // writable, initialized/uninitialized data
			// 1. the data.win image: a pointer to "FORM" <size> whose STRG chunk parses.
			for (auto& [b, e] : data)
				for (auto* p = b; p < e && !m_Image; p++)
					if (Readable(*p, 8) && *(uint32_t*)*p == 0x4D524F46 /* FORM */ && ParseStrg((const uint8_t*)*p))
						m_Image = (const uint8_t*)*p;
			if (!m_Image) { error = "data.win image not found"; return false; }
			// 2. the table: a pointer to uint32[] starting with STRG's first offsets.
			for (auto& [b, e] : data)
				for (auto* p = b; p < e && !m_TableSlot; p++)
					if (*p != (uint64_t)m_Image && Readable(*p, 32) && memcmp((void*)*p, m_StrgOffsets, 32) == 0)
						m_TableSlot = (uint32_t**)p;
			if (!m_TableSlot) { error = "string table not found"; return false; }
			m_Capacity = m_Count;
			return true;
		}

		// Runtime index of `s`: an existing string's index, or a new appended entry.
		bool Intern(const std::string& s, uint32_t& index)
		{
			if (!Discover()) return false;
			if (m_Index.empty())
				for (uint32_t i = 0; i < m_Count; i++)
				{
					const uint8_t* e = m_Image + (*m_TableSlot)[i];
					m_Index.emplace(std::string((const char*)e + 4, *(const uint32_t*)e), i);   // first wins
				}
			if (auto it = m_Index.find(s); it != m_Index.end()) { index = it->second; return true; }
			uint8_t* text = Alloc((uint32_t)s.size() + 5);
			if (!text) { error = "no memory within 4 GB above the data.win image"; return false; }
			*(uint32_t*)text = (uint32_t)s.size();
			memcpy(text + 4, s.data(), s.size());
			text[4 + s.size()] = 0;
			if (m_Count == m_Capacity)
			{
				uint32_t cap = m_Capacity * 2 + 16;
				auto* grown = new (std::nothrow) uint32_t[cap];
				if (!grown) { error = "out of memory"; return false; }
				memcpy(grown, *m_TableSlot, m_Count * 4ull);
				*m_TableSlot = grown;   // the old table (inside the image, or our previous copy) stays valid
				m_Capacity = cap;
			}
			(*m_TableSlot)[m_Count] = (uint32_t)(text - m_Image);
			index = m_Count++;
			m_Index.emplace(s, index);
			return true;
		}

	private:
		const uint8_t* m_Image = nullptr;
		uint32_t** m_TableSlot = nullptr;
		uint32_t m_Count = 0, m_Capacity = 0;
		uint32_t m_StrgOffsets[8] = {};
		std::unordered_map<std::string, uint32_t> m_Index;
		uint8_t* m_Pool = nullptr;
		size_t m_PoolLeft = 0;
		ReadableCache Readable;
		bool ParseStrg(const uint8_t* form)
		{
			uint32_t size = *(const uint32_t*)(form + 4);
			if (size < 16 || !Readable((uint64_t)form, size + 8ull)) return false;
			for (uint32_t o = 8; o + 8 <= size + 8;)
			{
				uint32_t len = *(const uint32_t*)(form + o + 4);
				if (memcmp(form + o, "STRG", 4) == 0)
				{
					uint32_t n = *(const uint32_t*)(form + o + 8);
					if (n < 8) return false;
					m_Count = n;
					memcpy(m_StrgOffsets, form + o + 12, sizeof(m_StrgOffsets));
					return true;
				}
				o += 8 + len;
			}
			return false;
		}

		uint8_t* Alloc(uint32_t n)
		{
			n = (n + 7) & ~7u;
			if (n > m_PoolLeft)
			{
				size_t want = n > 0x10000 ? (n + 0xFFFF) & ~0xFFFFull : 0x10000;
				uint64_t lo = (uint64_t)m_Image, hi = lo + 0xFFFF0000ull - want;
				MEMORY_BASIC_INFORMATION mbi;
				m_Pool = nullptr;
				for (uint64_t a = lo; a < hi && VirtualQuery((void*)a, &mbi, sizeof(mbi)); a = (uint64_t)mbi.BaseAddress + mbi.RegionSize)
				{
					uint64_t start = ((uint64_t)mbi.BaseAddress + 0xFFFF) & ~0xFFFFull;
					if (mbi.State == MEM_FREE && start + want <= (uint64_t)mbi.BaseAddress + mbi.RegionSize && start + want <= hi)
						if ((m_Pool = (uint8_t*)VirtualAlloc((void*)start, want, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)))
							break;
				}
				if (!m_Pool) return nullptr;
				m_PoolLeft = want;
			}
			uint8_t* r = m_Pool;
			m_Pool += n;
			m_PoolLeft -= n;
			return r;
		}
	};

	// ---- the runner's script table ------------------------------------------------------------
	//
	// Script ids are 100000 + an index into Script_Main.cpp's arrays, filled from SCPT at load
	// (LoadGameData_ProcessChunk_SCPT; DELTARUNE RE/10 "Script table"). Around the CScript** slot:
	//   2023 runners (DELTARUNE 2023.6):        2024 runners (Dwarf Eats Mountain 2024.14):
	//     slot - 0x18  char**  names               slot - 0x20  int32  count
	//     slot - 0x10  int32   count               slot - 0x08  int32  length (== count)
	//     slot - 0x08  int32   length (== count)   slot         CScript** scripts
	//     slot         CScript** scripts           slot + 0x08  std::vector<std::string> names
	// count bounds every Script_GetById; names[i] serves script_get_name, error messages and the
	// by-name lookup (which scans from the end, so the newest declaration of a name wins).
	// The slot is found by value: the qword in the exe's data sections whose target array holds
	// the same CScript* as YYTK GetScriptData(i). Then each layout is verified (lengths equal,
	// names[i] == CScript::m_Name, count bounds GetScriptData) instead of trusted.
	//
	// A child entry becomes a new CScript appended here: m_Code is the child's CCode,
	// m_CompiledIndex has bit 31 set for a constructor (gml_method copies it into the method's
	// constructor flag, which `new` checks) and 0x7FFFFFFF as index, so no load-time per-index
	// table covers it. Arrays, names and the record come from the runner's allocator (YYAlloc,
	// MemoryManager), because Script_Free releases them at game end. The record's vtable is ours:
	// its destructor does nothing, since the runner's would delete our CCode through a vtable it
	// does not have. Grown arrays replace the runner's; the old ones are left alive, not freed.
	class RunnerScripts
	{
	public:
		std::string error;

		bool Ready() const { return m_Slot != nullptr; }
		int32_t Count() const { return m_Slot ? *m_Count : 0; }
		const char* Layout() const { return !m_Slot ? "none" : m_Vector ? "2024 (names vector)" : "2023 (names array)"; }

		bool Discover(YYTKInterface* yytk)
		{
			if (m_Slot) return true;
			m_Yytk = yytk;
			std::vector<std::pair<int, void*>> known;   // (index, CScript*)
			for (int i = 0; i < 64 && known.size() < 8; i++)
			{
				CScript* s = nullptr;
				if (AurieSuccess(yytk->GetScriptData(i, s)) && s) known.push_back({ i, s });
			}
			if (known.size() < 2) { error = "fewer than 2 scripts from GetScriptData"; return false; }
			for (auto& [b, e] : ExeDataSections())
				for (auto* p = b + 4; p + 4 < e && !m_Slot; p++)
				{
					auto** arr = (void**)*p;
					bool ok = Readable(*p, (known.back().first + 1) * 8ull);
					for (size_t j = 0; ok && j < known.size(); j++) ok = arr[known[j].first] == known[j].second;
					if (ok && (VerifyArray(p, known) || VerifyVector(p, known))) m_Slot = (void***)p;
				}
			if (!m_Slot) { if (error.empty()) error = "script table not found"; return false; }
			m_Length = (int32_t*)((uint8_t*)m_Slot - 0x08);
			m_Count = (int32_t*)((uint8_t*)m_Slot - (m_Vector ? 0x20 : 0x10));
			m_Capacity = *m_Count;
			void** vt = *(void***)known[0].second;   // the runner's CScript vtable
			m_Vtable[0] = vt[-1];                     // RTTI complete-object locator
			m_Vtable[1] = (void*)&KeepScript;
			for (int i = 2; i < 5; i++) m_Vtable[i] = Readable(vt + i - 1, 8) ? vt[i - 1] : nullptr;
			return true;
		}

		// Appends a script running `ccode`; `id` = 100000 + its index. Game thread only.
		bool Append(const std::string& name, void* ccode, bool constructor, int& id)
		{
			if (!m_Slot) { error = "script table not discovered"; return false; }
			const auto& rt = m_Yytk->GetRunnerInterface();
			if (!rt.YYAlloc) { error = "no YYAlloc in the runner interface"; return false; }
			const int32_t n = *m_Count;
			if (n >= m_Capacity)
			{
				const int32_t cap = n + 64;
				auto** scripts = (void**)Alloc(rt, cap * 8ull);
				if (!scripts) { error = "YYAlloc failed"; return false; }
				memcpy(scripts, *m_Slot, n * 8ull);
				if (!m_Vector)
				{
					auto** names = (char**)Alloc(rt, cap * 8ull);
					if (!names) { error = "YYAlloc failed"; return false; }
					memcpy(names, *NamesArray(), n * 8ull);
					*NamesArray() = names;
				}
				*m_Slot = scripts;
				m_Capacity = cap;
			}
			if (m_Vector && !GrowVector(rt, n + 1)) return false;
			auto* rec = (uint8_t*)Alloc(rt, kScriptSize);
			char* recName = Dup(rt, name);
			if (!rec || !recName) { error = "YYAlloc failed"; return false; }
			*(void**)rec = &m_Vtable[1];
			*(void**)(rec + kScriptCode) = ccode;
			*(uint32_t*)(rec + kScriptIndex) = (constructor ? 0x80000000u : 0u) | 0x7FFFFFFFu;
			*(const char**)(rec + kScriptName) = recName;
			if (m_Vector)
			{
				if (!PushString(rt, name)) return false;
			}
			else
			{
				char* listName = Dup(rt, name);
				if (!listName) { error = "YYAlloc failed"; return false; }
				(*NamesArray())[n] = listName;
			}
			(*m_Slot)[n] = rec;
			*m_Length = n + 1;
			*m_Count = n + 1;   // last: publishes the entry
			id = kScriptIdBase + n;
			return true;
		}

	private:
		static constexpr size_t kScriptSize = 0x38, kScriptCode = 0x08, kScriptIndex = 0x20, kScriptName = 0x28;
		static constexpr size_t kStdString = 32;   // MSVC std::string: buffer/pointer[16], size, capacity
		YYTKInterface* m_Yytk = nullptr;
		void*** m_Slot = nullptr;
		bool m_Vector = false;
		int32_t* m_Count = nullptr, *m_Length = nullptr;
		int32_t m_Capacity = 0;
		void* m_Vtable[5] = {};
		ReadableCache Readable;

		static void* KeepScript(void* self, unsigned) { return self; }   // CScript's virtual destructor

		char*** NamesArray() const { return (char***)((uint8_t*)m_Slot - 0x18); }
		uint8_t** Vector() const { return (uint8_t**)((uint8_t*)m_Slot + 0x08); }   // begin, end, capacity end

		static void* Alloc(const YYRunnerInterface& rt, size_t n)
		{
			void* p = rt.YYAlloc((int)n);
			if (p) memset(p, 0, n);
			return p;
		}

		static char* Dup(const YYRunnerInterface& rt, const std::string& s)
		{
			auto* p = (char*)Alloc(rt, s.size() + 1);
			if (p) memcpy(p, s.c_str(), s.size());
			return p;
		}

		static const char* StdStringChars(const uint8_t* s)
		{
			return *(const uint64_t*)(s + 24) >= 16 ? *(const char* const*)s : (const char*)s;
		}

		// Makes room for `count` names. The strings move bitwise (MSVC std::string is trivially
		// relocatable); the old buffer is not freed, so nothing is destroyed twice.
		bool GrowVector(const YYRunnerInterface& rt, int32_t count)
		{
			uint8_t** v = Vector();
			if ((size_t)(v[2] - v[0]) >= count * kStdString) return true;
			const size_t used = v[1] - v[0], cap = (count + 63ull) * kStdString;
			auto* buf = (uint8_t*)Alloc(rt, cap);
			if (!buf) { error = "YYAlloc failed"; return false; }
			memcpy(buf, v[0], used);
			v[0] = buf;
			v[1] = buf + used;
			v[2] = buf + cap;
			return true;
		}

		bool PushString(const YYRunnerInterface& rt, const std::string& name)
		{
			uint8_t** v = Vector();
			uint8_t* s = v[1];
			memset(s, 0, kStdString);
			if (name.size() < 16)
			{
				memcpy(s, name.c_str(), name.size());
				*(uint64_t*)(s + 24) = 15;
			}
			else
			{
				char* heap = Dup(rt, name);
				if (!heap) { error = "YYAlloc failed"; return false; }
				*(char**)s = heap;
				*(uint64_t*)(s + 24) = name.size();
			}
			*(uint64_t*)(s + 16) = name.size();
			v[1] = s + kStdString;
			return true;
		}

		bool CheckCommon(uint64_t* slot, int32_t count, const std::vector<std::pair<int, void*>>& known, const char* layout)
		{
			const int32_t length = *(int32_t*)((uint8_t*)slot - 0x08);
			if (count != length || count <= known.back().first)
			{
				error = std::string("script table layout not recognized (") + layout + ": count " + std::to_string(count) + ", length " + std::to_string(length) + ")";
				return false;
			}
			CScript* beyond = nullptr;
			if (AurieSuccess(m_Yytk->GetScriptData(count, beyond)) && beyond) { error = "script count does not bound GetScriptData"; return false; }
			return true;
		}

		bool NameMatches(const char* listed, void* script)
		{
			const char* own = *(const char**)((uint8_t*)script + kScriptName);
			return listed && own && Readable(listed, 1) && Readable(own, 1) && strcmp(listed, own) == 0;
		}

		bool VerifyArray(uint64_t* slot, const std::vector<std::pair<int, void*>>& known)
		{
			const int32_t count = *(int32_t*)((uint8_t*)slot - 0x10);
			auto** names = *(char***)((uint8_t*)slot - 0x18);
			if (!CheckCommon(slot, count, known, "2023") || !Readable(names, count * 8ull)) return false;
			for (auto& [i, s] : known)
				if (!NameMatches(names[i], s)) { error = "script names do not match the table (2023)"; return false; }
			m_Vector = false;
			return true;
		}

		bool VerifyVector(uint64_t* slot, const std::vector<std::pair<int, void*>>& known)
		{
			const int32_t count = *(int32_t*)((uint8_t*)slot - 0x20);
			auto** v = (uint8_t**)(slot + 1);
			if (!CheckCommon(slot, count, known, "2024")) return false;
			if (v[1] < v[0] || v[2] < v[1] || (size_t)(v[1] - v[0]) != count * kStdString || !Readable(v[0], v[1] - v[0]))
			{ error = "script names vector not recognized (2024)"; return false; }
			for (auto& [i, s] : known)
				if (!NameMatches(StdStringChars(v[0] + i * kStdString), s)) { error = "script names do not match the table (2024)"; return false; }
			m_Vector = true;
			return true;
		}
	};

	// ---- linker ----------------------------------------------------------------------------

	// CCode / VMBuffer fields Code_Execute and VM::Exec read (same offsets on the 2024 VM and
	// YYC runners; see RUNTIME_COMPILER.md "YYC: running linked bytecode").
	constexpr size_t kCCodeSize = 0xB8, kCCodeKind = 0x10, kCCodeVmBuffer = 0x68, kCCodeDebugInfo = 0x70,
		kCCodeName = 0x80, kCCodeIndex = 0x88, kCCodeCompiledFn = 0x90, kCCodeOffset = 0x9C,
		kCCodeLocals = 0xA0, kCCodeArgs = 0xA4, kCCodeFlags = 0xA8;
	constexpr size_t kVmBufferSize = 0x30, kVmBufferLength = 0x08, kVmBufferCode = 0x18, kVmBufferPrepared = 0x20;

	// Runner-owned VMBuffer/CCode storage is never freed. Raw aligned operator new avoids MSVC
	// C2956 for an aligned array new-expression under /std:c++latest.
	inline unsigned char* AllocZeroAligned16(size_t size)
	{
		auto* p = static_cast<unsigned char*>(::operator new[](size, std::align_val_t(16)));
		memset(p, 0, size);
		return p;
	}

	struct LinkedChild
	{
		std::string name;             // gml_Script_*
		int id = -1;                  // script id (100000 + index in the runner's script table)
		void* ccode = nullptr;        // the child's CCode: same VMBuffer as the parent, own entry offset
	};

	struct Linked
	{
		std::string name;
		void* ccode = nullptr;        // runner CCode layout, pass to ExecuteCodeObject
		uint32_t* code = nullptr;     // linked bytecode (owned by the VMBuffer, never freed)
		size_t words = 0;
		int loweredScriptCalls = 0;   // YYC: call.i <script> rewritten to script_execute
		int newStrings = 0;           // strings appended to the runner's table
		std::vector<LinkedChild> children;   // functions the object declares, one runner script each
	};

	// True if this process's YYToolkit implements YYTKInterface::ExecuteCodeObject (and
	// IsYYCRunner). Older builds have a shorter interface vtable: calling the missing slot jumps
	// into data and crashes the game, so check before constructing a Linker. A virtual is called
	// through a pointer-to-member via a vcall thunk, MSVC "jmp [rax+disp]" or clang-cl
	// "mov rax,[rax+disp]; jmp rax"; disp is the slot's byte offset in the vtable.
	inline bool HasExecuteCodeObject(YYTK::YYTKInterface* yytk)
	{
		// YYToolkit 5.1+ answers directly (feature query, fork ROADMAP 25). Older builds report
		// every feature absent, but fork 5.0 builds from 85ce5b9 on still have the slot, so
		// fall back to probing the vtable.
		if (YYTK::YYTKHasFeature(yytk, YYTK::YYTK_FEATURE_EXECUTE_CODE_OBJECT))
			return true;
		auto member = &YYTK::YYTKInterface::ExecuteCodeObject;
		const uint8_t* thunk = nullptr;
		memcpy(&thunk, &member, sizeof(thunk));
		MEMORY_BASIC_INFORMATION mbi{};
		if (!yytk || !thunk || !VirtualQuery(thunk, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
		if (thunk[0] == 0xE9) thunk += 5 + *(const int32_t*)(thunk + 1);   // incremental-link stub
		long disp = -1;
		for (int i = 0; i < 16 && disp < 0; i++)
		{
			const bool jmp = thunk[i] == 0xFF, mov = thunk[i] == 0x48 && thunk[i + 1] == 0x8B;
			if (!jmp && !mov) continue;
			const uint8_t modrm = mov ? thunk[i + 2] : thunk[i + 1];
			const uint8_t* at = thunk + i + (mov ? 3 : 2);
			if (modrm == (jmp ? 0x60 : 0x40)) disp = *at;
			else if (modrm == (jmp ? 0xA0 : 0x80)) disp = *(const int32_t*)at;
		}
		if (disp < 0) return false;
		void* entry = (*(void***)yytk)[disp / 8];
		return entry && VirtualQuery(entry, &mbi, sizeof(mbi)) &&
			(mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
	}

	class Linker
	{
	public:
		// Check HasExecuteCodeObject(yytk) first: IsYYCRunner is part of the same interface addition.
		explicit Linker(YYTK::YYTKInterface* yytk) : m_Yytk(yytk) { m_Yyc = yytk->IsYYCRunner(); }

		bool IsYYC() const { return m_Yyc; }
		size_t LinkedCount() const { return m_Cache.size(); }
		RunnerStrings& Strings() { return m_Strings; }
		RunnerScripts& Scripts() { return m_Scripts; }

		// Script id of a function some linked object declared (the newest declaration wins), or -1.
		int DeclaredScript(const std::string& name) const
		{
			auto it = m_Declared.find(name);
			return it == m_Declared.end() ? -1 : it->second;
		}

		// Links `obj` against the running game. On failure returns nullptr and sets `err`.
		// Linking the same object again (same name, code, relocations and children, and the same
		// earlier declarations for the functions it calls) returns the first result, so relinking
		// never allocates.
		//
		// Functions the object declares (obj.children) each become a new runner script; func
		// relocations resolve in this order: the object's own children, functions declared by
		// objects linked before (newest first), then the runner's names (GetNamedRoutineIndex).
		Linked* Link(const Object& obj, std::string& err)
		{
			std::string key = obj.name;
			key.append(1, '\0').append((const char*)obj.code.data(), obj.code.size() * 4);
			for (auto& r : obj.relocs)
			{
				key.append(1, '\0').append(std::to_string(r.offset)).append(r.kind).append(1, ':').append(r.name);
				if (r.kind == "func" && !OwnChild(obj, r.name))
					if (int id = DeclaredScript(r.name); id >= 0) key.append(1, '=').append(std::to_string(id));
			}
			for (auto& c : obj.children)
				key.append(1, '\0').append("child ").append(std::to_string(c.offset)).append(1, ' ').append(std::to_string(c.locals))
					.append(1, ' ').append(std::to_string(c.args)).append(c.constructor ? " c " : " f ").append(c.name);
			if (auto it = m_Cache.find(key); it != m_Cache.end())
			{
				for (auto& c : it->second->children) m_Declared[c.name] = c.id;   // linking again re-declares
				return it->second;
			}
			Linked* linked = LinkNew(obj, err);
			if (linked) m_Cache.emplace(std::move(key), linked);
			return linked;
		}

		// Runs linked code as `self` (and `other`); SEH-guarded. Returns false on a fault or a
		// false Code_Execute, with `err` set. The VM's own state is not unwound after a fault;
		// treat the process as unstable and stop running linked code.
		bool Run(Linked* l, CInstance* self, CInstance* other, RValue& result, std::string& err)
		{
			AurieStatus st = AURIE_SUCCESS;
			Fault f{};
			DWORD ex = SehRun(l->ccode, self, other, &result, &st, &f);
			if (ex)
			{
				char b[160];
				snprintf(b, sizeof(b), "exception 0x%08lX at %s, address 0x%llx", ex, Where(f.address).c_str(), (unsigned long long)f.target);
				err = b;
				return false;
			}
			if (!AurieSuccess(st)) { err = std::string("ExecuteCodeObject: ") + AurieStatusToString(st); return false; }
			return true;
		}

	private:
		static bool OwnChild(const Object& obj, const std::string& name)
		{
			for (auto& c : obj.children) if (c.name == name) return true;
			return false;
		}

		Linked* LinkNew(const Object& obj, std::string& err)
		{
			std::vector<uint32_t> code = obj.code;
			std::vector<Reloc> relocs = obj.relocs;
			auto* out = new Linked();
			out->name = obj.name;

			// 0. children: the runner script ids they will get (appended at the end, step 4).
			std::map<std::string, int> funcIds;
			std::unordered_set<int> vmScripts;   // ids whose script runs bytecode (never lowered)
			if (!obj.children.empty())
			{
				if (!m_Scripts.Discover(m_Yytk)) { err = "script table: " + m_Scripts.error; delete out; return nullptr; }
				int next = kScriptIdBase + m_Scripts.Count();
				for (auto& c : obj.children)
				{
					if (funcIds.count(c.name)) { err = "function declared twice: " + c.name; delete out; return nullptr; }
					funcIds[c.name] = next;
					vmScripts.insert(next++);
				}
			}
			// 1. function ids (needed first: scripts are lowered on YYC).
			for (auto& r : relocs)
				if (r.kind == "func" && !funcIds.count(r.name))
				{
					int id = DeclaredScript(r.name);
					if (id >= 0) vmScripts.insert(id);
					else if (!AurieSuccess(m_Yytk->GetNamedRoutineIndex(r.name.c_str(), &id)) || id < 0)
					{ err = "unresolved function " + r.name; delete out; return nullptr; }
					funcIds[r.name] = id;
				}
			std::vector<uint32_t> entries;   // word index of each child's entry
			for (auto& c : obj.children) entries.push_back(c.offset / 4);
			// 2. YYC: call.i <script> -> push.i <script id>; conv.i.v; call.i script_execute(argc + 1).
			//    Only the game's compiled scripts: a declared function's script holds bytecode, so
			//    the VM calls it directly.
			if (m_Yyc)
			{
				std::vector<uint32_t> calls;   // word index of each script call
				for (auto& r : relocs)
					if (r.kind == "func" && (uint8_t)(code[r.offset / 4] >> 24) == kOpCall && funcIds[r.name] >= kScriptIdBase && !vmScripts.count(funcIds[r.name]))
						calls.push_back(r.offset / 4);
				if (!calls.empty())
				{
					int scriptExecute = -1;
					if (!AurieSuccess(m_Yytk->GetNamedRoutineIndex("script_execute", &scriptExecute)) || scriptExecute < 0)
					{ err = "script_execute not found"; delete out; return nullptr; }
					if (!LowerScriptCalls(code, relocs, entries, calls, funcIds, scriptExecute, err)) { delete out; return nullptr; }
					out->loweredScriptCalls = (int)calls.size();
				}
			}
			// 3. operands
			RValue global;
			{
				CInstance* g = nullptr;
				m_Yytk->GetGlobalInstance(&g);
				global = RValue(g);
			}
			for (auto& r : relocs)
			{
				uint32_t& op = code[r.offset / 4 + 1];
				if (r.kind == "func")
				{
					if (IsPushRef(code[r.offset / 4]))   // (asset type << 24) | id
						op = (op & 0xFF000000u) | ((uint32_t)funcIds[r.name] & 0x00FFFFFFu);
					else if (op == 0) op = (uint32_t)funcIds[r.name];   // lowered calls already hold script_execute
				}
				else if (r.kind == "var")
				{
					int32_t id = -1;
					size_t builtin = 0;
					if (r.instType != -7 && AurieSuccess(m_Yytk->GetBuiltinVariableIndex(r.name, builtin)))
						id = (int32_t)builtin;
					else if (!AurieSuccess(m_Yytk->GetVariableSlot(global, r.name.c_str(), id)) || id < 0)
					{ err = "no variable slot for " + r.name; delete out; return nullptr; }
					op = (op & 0xF8000000u) | ((uint32_t)id & 0x07FFFFFFu);
				}
				else if (r.kind == "string")
				{
					uint32_t before = m_Strings.Count(), index = 0;
					if (!m_Strings.Intern(r.name, index)) { err = "string table: " + m_Strings.error; delete out; return nullptr; }
					if (m_Strings.Count() != before) out->newStrings++;
					op = index;
				}
			}
			out->code = new uint32_t[code.size()];
			memcpy(out->code, code.data(), code.size() * 4);
			out->words = code.size();
			out->ccode = MakeCCode(out->code, code.size(), obj);
			// 4. children: a CCode on the parent's VMBuffer entered at the child's offset (as the
			//    runner builds them from CODE), and a script record pointing at it.
			for (size_t i = 0; i < obj.children.size(); i++)
			{
				const Child& c = obj.children[i];
				void* vmbuf = *(void**)((uint8_t*)out->ccode + kCCodeVmBuffer);
				LinkedChild lc{ c.name, -1, MakeChildCCode(vmbuf, c, entries[i] * 4, m_Yyc) };
				if (!m_Scripts.Append(c.name, lc.ccode, c.constructor, lc.id))
				{ err = "script table: " + m_Scripts.error; return nullptr; }   // `out` leaks: earlier children are live
				if (lc.id != funcIds[c.name])
				{ err = "script table changed while linking " + c.name; return nullptr; }
				out->children.push_back(lc);
			}
			for (auto& c : out->children) m_Declared[c.name] = c.id;
			return out;
		}

	public:
		// Runs `push.s index; conv.s.v; ret.v` and returns the string the VM produced.
		bool ReadRunnerString(uint32_t index, std::string& value, std::string& err)
		{
			Object o;
			o.name = "gml_Script_gmlo_strcheck";
			o.code = { 0xC0060000, index, kConvSV, kRetV };
			auto* code = new uint32_t[o.code.size()];
			memcpy(code, o.code.data(), o.code.size() * 4);
			Linked l{ o.name, MakeCCode(code, o.code.size(), o), code, o.code.size() };
			CInstance* g = nullptr;
			m_Yytk->GetGlobalInstance(&g);
			RValue r;
			if (!Run(&l, g, g, r, err)) return false;
			value = r.ToString();
			return true;
		}

	private:
		YYTK::YYTKInterface* m_Yytk;
		bool m_Yyc = false;
		RunnerStrings m_Strings;
		RunnerScripts m_Scripts;
		std::map<std::string, Linked*> m_Cache;   // never freed, see the header comment
		std::unordered_map<std::string, int> m_Declared;   // gml_Script_* -> newest declaring script id

		struct Fault { uintptr_t address = 0, target = 0; };

		static DWORD Record(EXCEPTION_POINTERS* info, Fault* f)
		{
			if (info && info->ExceptionRecord)
			{
				f->address = (uintptr_t)info->ExceptionRecord->ExceptionAddress;
				if (info->ExceptionRecord->NumberParameters >= 2) f->target = info->ExceptionRecord->ExceptionInformation[1];
			}
			return EXCEPTION_EXECUTE_HANDLER;
		}

		// "module+0xRVA" for a code address.
		static std::string Where(uintptr_t a)
		{
			HMODULE m = nullptr;
			char path[MAX_PATH] = {}, b[MAX_PATH + 32];
			if (!a || !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)a, &m))
			{
				snprintf(b, sizeof(b), "0x%llx", (unsigned long long)a);
				return b;
			}
			GetModuleFileNameA(m, path, MAX_PATH);
			const char* leaf = strrchr(path, '\\');
			snprintf(b, sizeof(b), "%s+0x%llx", leaf ? leaf + 1 : path, (unsigned long long)(a - (uintptr_t)m));
			return b;
		}

		static void* MakeCCode(uint32_t* code, size_t words, const Object& obj)
		{
			auto* vmbuf = AllocZeroAligned16(kVmBufferSize);
			*(int32_t*)(vmbuf + kVmBufferLength) = (int32_t)(words * 4);
			*(void**)(vmbuf + kVmBufferCode) = code;
			auto* cc = AllocZeroAligned16(kCCodeSize);
			auto* name = new char[obj.name.size() + 1];
			memcpy(name, obj.name.c_str(), obj.name.size() + 1);
			*(int32_t*)(cc + kCCodeKind) = 1;
			*(void**)(cc + kCCodeVmBuffer) = vmbuf;
			*(const char**)(cc + kCCodeName) = name;
			*(int32_t*)(cc + kCCodeIndex) = -1;
			*(void**)(cc + kCCodeCompiledFn) = nullptr;   // YYC: null selects the VM path
			*(int32_t*)(cc + kCCodeLocals) = (int32_t)obj.locals;
			*(int32_t*)(cc + kCCodeArgs) = (int32_t)obj.args;
			return cc;
		}

		// A declared function's CCode: shares the parent's VMBuffer (one prepared buffer, as the
		// runner does for child entries) and starts at byte `entry`.
		static void* MakeChildCCode(void* vmbuf, const Child& c, uint32_t entry, bool yyc)
		{
			auto* cc = AllocZeroAligned16(kCCodeSize);
			auto* name = new char[c.name.size() + 1];
			memcpy(name, c.name.c_str(), c.name.size() + 1);
			*(int32_t*)(cc + kCCodeKind) = 1;
			*(void**)(cc + kCCodeVmBuffer) = vmbuf;
			*(const char**)(cc + kCCodeName) = name;
			*(int32_t*)(cc + kCCodeIndex) = -1;
			*(int32_t*)(cc + kCCodeOffset) = (int32_t)entry;
			*(int32_t*)(cc + kCCodeLocals) = (int32_t)c.locals;
			*(int32_t*)(cc + kCCodeArgs) = (int32_t)c.args;
			// Flags: bit 31 = constructor, as CCode_Construct sets it from the SCPT code id. On YYC
			// a constructor also gets bit 1. `new` runs a VM constructor with a Locals object sized
			// by the data.win's VARI max-locals count, which a YYC data.win does not have (0), and
			// then frees that object unless bit 0 or 1 is set: with 0 it frees null and faults
			// (Dwarf Eats Mountain exe+0xEDA65A). With bit 1 it skips the free; VM::Exec then
			// creates and frees the constructor's own Locals. Cost: calling such a constructor
			// as a plain function (no `new`) does not free that call's Locals.
			uint32_t flags = c.constructor ? 0x80000000u : 0u;
			if (c.constructor && yyc) flags |= 2;
			*(uint32_t*)(cc + kCCodeFlags) = flags;
			return cc;
		}

		DWORD SehRun(void* cc, CInstance* self, CInstance* other, RValue* result, AurieStatus* st, Fault* f)
		{
			__try { *st = m_Yytk->ExecuteCodeObject(self, other, (CCode*)cc, *result, 0); return 0; }
			__except (Record(GetExceptionInformation(), f)) { return GetExceptionCode(); }
		}

		// Inserts 3 words before each script call and fixes branch offsets, relocation offsets and
		// the child entry points (word indices in `entries`).
		static bool LowerScriptCalls(std::vector<uint32_t>& code, std::vector<Reloc>& relocs, std::vector<uint32_t>& entries,
			const std::vector<uint32_t>& calls, std::map<std::string, int>& funcIds, int scriptExecute, std::string& err)
		{
			constexpr uint32_t kInsert = 3;
			std::vector<uint32_t> starts;   // instruction start words
			for (uint32_t i = 0; i < code.size(); i += InstrWords(code[i])) starts.push_back(i);
			std::vector<uint32_t> shift(code.size() + 1, 0);   // insertions strictly before word i
			{
				uint32_t s = 0; size_t c = 0;
				std::vector<uint32_t> sorted = calls;
				std::sort(sorted.begin(), sorted.end());
				for (uint32_t i = 0; i <= code.size(); i++)
				{
					shift[i] = s;
					if (c < sorted.size() && sorted[c] == i) { s += kInsert; c++; }
				}
			}
			auto isCall = [&](uint32_t i) { return std::find(calls.begin(), calls.end(), i) != calls.end(); };
			std::map<uint32_t, int> callScript;   // call word -> script id
			for (auto& r : relocs)
				if (r.kind == "func" && isCall(r.offset / 4)) callScript[r.offset / 4] = funcIds[r.name];
			std::vector<uint32_t> out;
			out.reserve(code.size() + calls.size() * kInsert);
			for (uint32_t i : starts)
			{
				uint32_t n = InstrWords(code[i]);
				uint32_t w = code[i];
				if (isCall(i))
				{
					out.push_back(kPushI32);
					out.push_back((uint32_t)callScript[i]);
					out.push_back(kConvIV);
					uint32_t argc = (w & 0xFFFF) + 1;
					out.push_back((w & 0xFFFF0000u) | argc);
					out.push_back((uint32_t)scriptExecute);
					continue;
				}
				if (IsBranch(w) && (w & 0xFFFFFF) != 0xF00000)
				{
					int64_t target = (int64_t)i + BranchWords(w);
					if (target < 0 || target > (int64_t)code.size()) { err = "branch outside code"; return false; }
					int64_t now = (int64_t)i + shift[i];
					int64_t to = target + shift[target];   // lands on the inserted push.i of a lowered call
					w = (w & 0xFF800000u) | ((uint32_t)(to - now) & 0x7FFFFFu);
				}
				out.push_back(w);
				for (uint32_t k = 1; k < n; k++) out.push_back(code[i + k]);
			}
			for (auto& r : relocs)
			{
				uint32_t i = r.offset / 4;
				r.offset = (i + shift[i] + (isCall(i) ? kInsert : 0)) * 4;
			}
			for (auto& e : entries)
			{
				if (e > code.size()) { err = "child entry outside code"; return false; }
				e += shift[e];   // like a branch target: a child starting with a lowered call enters at its push.i
			}
			code.swap(out);
			return true;
		}
	};
}
