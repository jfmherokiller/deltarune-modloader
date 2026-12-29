// runner_names.hpp - the running game's id -> name tables, for unlinking live bytecode
// (gmlo_unlink.hpp, ROADMAP 68). Game thread only; read-only (nothing is allocated in the runner).
//
//   variable  id < 100000: the built-in variable table (YYTK GetBuiltinVariableInformation).
//             id >= 100000: 100000 + user slot. First every user variable listed in the VARI chunk
//             of the runner's loaded data.win image (RunnerStrings finds the image), mapped to the
//             slot YYTK GetVariableSlot returns without allocating (the runner registered every VARI
//             name at load); this needs no runner table layout. Names only added at run time fall
//             back to the runner's user variable name table, char*[slot], found by value from VARI
//             names spread over the slot range. An int32 count right before the pointer is used when
//             present (g_UserVarNameCount, RE/10 "Variable names"); DELTARUNE's live table (the
//             alternate table, RE/10) has none, and the table that also has names past the last
//             VARI slot is preferred over load-time copies.
//   function  id < 100000: the runner's built-in function table (the_functions: RFunction[] of 24
//             bytes {char*, routine, argc, usage} or 80 bytes {char[64], routine, ...}), found by
//             value from routines whose index and address YYTK reports; every answer is checked
//             back with GetNamedRoutineIndex. 100000 <= id < 500000: the script table
//             (GetScriptData, CScript::m_Name). id >= 500000: extension functions (500000 + the
//             EXTN function ID; RE/04). The runner keeps their names with the extension, so the
//             candidates are the FUNC chunk names of the loaded data.win image (every function the
//             game's code calls), each mapped through Code_Function_Find (GetNamedRoutineIndex),
//             which knows extensions; only names that resolve to an extension id are kept.
//   string    the runner's string table (RunnerStrings::Text).
// A layout that does not verify is reported, never guessed.
#pragma once
#include <cstdint>
#include <unordered_map>

#include "gmlo_link.hpp"
#include "gmlo_unlink.hpp"

namespace gmlo
{
	class RunnerNames final : public UnlinkNames
	{
	public:
		RunnerNames(YYTKInterface* yytk, RunnerStrings& strings) : m_Yytk(yytk), m_Strings(strings) {}
		std::string error;   // the last failure

		bool Variable(int32_t id, std::string& name) override
		{
			if (id < 0) return Fail("negative variable id");
			if (id < kScriptIdBase)
			{
				RVariableRoutine* routine = nullptr;   // { const char* name; getter; setter; bool can_set }
				if (!AurieSuccess(m_Yytk->GetBuiltinVariableInformation((size_t)id, routine)) || !routine || !Readable(routine, 8))
					return Fail("no built-in variable " + std::to_string(id));
				return CString(*(const char* const*)routine, name);
			}
			// Every name in the game's VARI chunk, with the slot the runner gave it; then the
			// runner's own name table for names added at run time (if its layout is known).
			if (!m_VariTried)
			{
				m_VariTried = true;
				std::vector<std::pair<std::string, int32_t>> all;
				if (KnownUserVariables(all, SIZE_MAX)) for (auto& [n, slot] : all) m_VariNames.emplace(slot, n);
				else m_VariError = error;
			}
			if (const auto it = m_VariNames.find(id - kScriptIdBase); it != m_VariNames.end()) { name = it->second; return true; }
			if (!DiscoverVariables())
				return Fail("variable id " + std::to_string(id) + " is not a VARI name of the loaded data.win" +
					(m_VariError.empty() ? "" : " (" + m_VariError + ")") + ", and " + error);
			const int32_t slot = id - kScriptIdBase;
			if (m_VarCount && slot >= *m_VarCount) return Fail("variable id " + std::to_string(id) + " beyond the name table (" + std::to_string(*m_VarCount) + ")");
			const char* const* names = *m_VarNames;
			if (!Readable(names + slot, 8)) return Fail("variable name table not readable");
			// Without a count the table's end is unknown: only accept an entry that reads as a name
			if (!m_VarCount && (!names[slot] || !PlausibleName(names[slot]))) return Fail("variable id " + std::to_string(id) + " has no name in the runner's table");
			return CString(names[slot], name);
		}

		bool Function(int32_t id, std::string& name) override
		{
			if (id < 0) return Fail("negative function id");
			if (id >= kExtensionIdBase) return ExtensionFunction(id, name);
			if (id >= kScriptIdBase)
			{
				CScript* s = nullptr;
				if (!AurieSuccess(m_Yytk->GetScriptData(id - kScriptIdBase, s)) || !s || !Readable(s, 0x30))
					return Fail("no script " + std::to_string(id));
				return CString(*(const char* const*)((const uint8_t*)s + 0x28), name);   // CScript::m_Name
			}
			if (!DiscoverFunctions()) return false;
			const uint8_t* entry = *m_FnTable + (size_t)id * m_FnStride;
			if (!Readable(entry, m_FnStride)) return Fail("built-in function " + std::to_string(id) + " not readable");
			if (m_FnStride == 24) { if (!CString(*(const char* const*)entry, name)) return false; }
			else name.assign((const char*)entry, strnlen((const char*)entry, 64));
			int check = -1;   // the table has no count: the runner's own lookup confirms the entry
			if (name.empty() || !AurieSuccess(m_Yytk->GetNamedRoutineIndex(name.c_str(), &check)) || check != id)
				return Fail("built-in function " + std::to_string(id) + " not in the runner's table");
			return true;
		}

		bool String(uint32_t index, std::string& text) override
		{
			if (m_Strings.Text(index, text)) return true;
			return Fail(m_Strings.error);
		}

		// The runner's char*[slot] user variable name table, found by value: a pointer in the exe's
		// data whose entries match known VARI names at slots spread over the whole range. The count
		// next to it is optional (DELTARUNE's live table has none); some runners also keep copies that
		// only cover the names known at load, so the table with names past the last known slot wins.
		bool DiscoverVariables()
		{
			if (m_VarNames) return true;
			if (m_VarTried) return Fail(m_VarError);
			m_VarTried = true;
			std::vector<std::pair<std::string, int32_t>> known;
			if (!m_VariNames.empty())
			{
				std::vector<std::pair<int32_t, const std::string*>> bySlot;
				for (auto& [slot, n] : m_VariNames) bySlot.push_back({ slot, &n });
				std::sort(bySlot.begin(), bySlot.end());
				for (size_t i = 0; i < 16; i++)
				{
					auto& [slot, n] = bySlot[i * (bySlot.size() - 1) / 15];
					if (known.empty() || known.back().second != slot) known.push_back({ *n, slot });
				}
			}
			else if (!KnownUserVariables(known, 12)) { m_VarError = "variable names: " + error; return false; }
			int32_t maxSlot = 0;
			for (auto& k : known) maxSlot = (std::max)(maxSlot, k.second);
			int best = -1;
			for (auto& [b, e] : ExeDataSections())
				for (auto* p = b; p < e; p++)
				{
					const char* const* names = (const char* const*)*p;
					if (!Readable(names, (maxSlot + 1) * 8ull)) continue;
					bool ok = true;
					for (size_t i = 0; ok && i < known.size(); i++)
					{
						const char* s = names[known[i].second];
						ok = s && Readable(s, known[i].first.size() + 1) && strcmp(s, known[i].first.c_str()) == 0;
					}
					if (!ok) continue;
					int beyond = 0;
					for (int32_t slot = maxSlot + 1; slot <= maxSlot + 32 && Readable(names + slot, 8); slot++)
						beyond += PlausibleName(names[slot]);
					if (beyond > best)
					{
						best = beyond;
						m_VarNames = (const char* const**)p;
						const int32_t count = p > b ? *(const int32_t*)((const uint8_t*)p - 4) : 0;
						m_VarCount = count > maxSlot && count <= 10000000 ? (const int32_t*)((const uint8_t*)p - 4) : nullptr;
					}
				}
			if (!m_VarNames) { m_VarError = "the runner's variable name table was not found (an unknown layout)"; return Fail(m_VarError); }
			return true;
		}

		// A name entry of the variable name table: readable printable text. Struct member names
		// added at run time may be any text, not only identifiers.
		bool PlausibleName(const char* s)
		{
			size_t n = 0;
			while (n < 256 && Readable(s + n, 1) && s[n]) { if ((unsigned char)s[n] < 0x20) return false; n++; }
			return n > 0 && n < 256 && Readable(s + n, 1);
		}

		bool DiscoverFunctions()
		{
			if (m_FnTable) return true;
			if (m_FnTried) return Fail(m_FnError);
			m_FnTried = true;
			struct Known { const char* name; int index; void* fn; };
			std::vector<Known> known;
			for (const char* n : { "abs", "floor", "string", "real", "show_debug_message", "array_length", "instance_exists", "is_string", "method", "variable_instance_get" })
			{
				int index = -1;
				PVOID fn = nullptr;
				if (AurieSuccess(m_Yytk->GetNamedRoutineIndex(n, &index)) && index >= 0 && index < kScriptIdBase &&
					AurieSuccess(m_Yytk->GetNamedRoutinePointer(n, &fn)) && fn)
					known.push_back({ n, index, fn });
			}
			if (known.size() < 3) { m_FnError = "fewer than 3 known built-in functions"; return Fail(m_FnError); }
			int maxIndex = 0;
			for (auto& k : known) maxIndex = (std::max)(maxIndex, k.index);
			for (auto& [b, e] : ExeDataSections())
				for (auto* p = b; p < e && !m_FnTable; p++)
					for (size_t stride : { size_t(24), size_t(80) })
					{
						const uint8_t* table = (const uint8_t*)*p;
						if (!Readable(table, (maxIndex + 1) * stride)) continue;
						bool ok = true;
						for (size_t i = 0; ok && i < known.size(); i++)
						{
							const uint8_t* entry = table + known[i].index * stride;
							const size_t routine = stride == 24 ? 8 : 64;
							ok = *(void* const*)(entry + routine) == known[i].fn &&
								(stride == 24 ? (*(const char* const*)entry && Readable(*(const char* const*)entry, strlen(known[i].name) + 1) &&
									strcmp(*(const char* const*)entry, known[i].name) == 0)
									: strncmp((const char*)entry, known[i].name, 64) == 0);
						}
						if (ok) { m_FnTable = (const uint8_t* const*)p; m_FnStride = stride; break; }
					}
			if (!m_FnTable) { m_FnError = "the runner's built-in function table was not found"; return Fail(m_FnError); }
			return true;
		}

	private:
		YYTKInterface* m_Yytk;
		RunnerStrings& m_Strings;
		ReadableCache Readable;
		const char* const** m_VarNames = nullptr;
		const int32_t* m_VarCount = nullptr;
		bool m_VarTried = false, m_FnTried = false, m_ExtTried = false, m_VariTried = false;
		std::unordered_map<int32_t, std::string> m_VariNames;   // user variable slot -> VARI name
		std::string m_VariError;
		std::string m_VarError, m_FnError, m_ExtError;
		std::unordered_map<int32_t, std::string> m_ExtNames;   // extension function id -> name
		const uint8_t* const* m_FnTable = nullptr;
		size_t m_FnStride = 0;

		bool Fail(const std::string& why) { error = why; return false; }

		bool CString(const char* s, std::string& out)
		{
			if (!s || !Readable(s, 1)) return Fail("name not readable");
			size_t n = 0;
			while (n < 512 && Readable(s + n, 1) && s[n]) n++;
			if (n == 0 || n == 512) return Fail("bad name");
			out.assign(s, n);
			return true;
		}

		// The body and length of a chunk of the loaded data.win image (FORM: 8-byte header, then
		// {4-char name, uint32 length, body} chunks).
		bool FindChunk(const char* tag, const uint8_t*& body, uint32_t& length)
		{
			if (!m_Strings.Discover()) return Fail(m_Strings.error);
			const uint8_t* form = (const uint8_t*)m_Strings.Image();
			const uint32_t size = *(const uint32_t*)(form + 4);
			for (uint32_t o = 8; o + 8 <= size + 8;)
			{
				const uint32_t len = *(const uint32_t*)(form + o + 4);
				if (memcmp(form + o, tag, 4) == 0) { body = form + o + 8; length = len; return true; }
				o += 8 + len;
			}
			return Fail(std::string("no ") + tag + " chunk in the data.win image");
		}

		// A chunk-relative string reference (offset of the characters, uint32 length before them).
		bool ImageString(uint32_t at, size_t maxLen, std::string& out)
		{
			const uint8_t* form = (const uint8_t*)m_Strings.Image();
			const uint32_t size = *(const uint32_t*)(form + 4);
			if (at < 4 || at >= size + 8) return false;
			const uint32_t len = *(const uint32_t*)(form + at - 4);
			if (len == 0 || len > maxLen || at + len > size + 8) return false;
			out.assign((const char*)form + at, len);
			return true;
		}

		bool ExtensionFunction(int32_t id, std::string& name)
		{
			if (!m_ExtTried)
			{
				m_ExtTried = true;
				const uint8_t* func = nullptr;
				uint32_t funcLen = 0;
				if (!FindChunk("FUNC", func, funcLen) || funcLen < 4) m_ExtError = "extension names: " + error;
				else
				{
					// Bytecode 15+: uint32 count, then 12-byte entries {name chars offset,
					// occurrences, first address}.
					const uint32_t count = *(const uint32_t*)func;
					for (uint32_t i = 0; i < count && 4 + (i + 1) * 12ull <= funcLen; i++)
					{
						std::string candidate;
						if (!ImageString(*(const uint32_t*)(func + 4 + i * 12), 256, candidate) ||
							candidate.rfind("gml_", 0) == 0) continue;   // scripts and code entries
						int index = -1;
						if (AurieSuccess(m_Yytk->GetNamedRoutineIndex(candidate.c_str(), &index)) && index >= kExtensionIdBase)
							m_ExtNames.emplace(index, std::move(candidate));
					}
				}
			}
			const auto it = m_ExtNames.find(id);
			if (it != m_ExtNames.end()) { name = it->second; return true; }
			return Fail(m_ExtError.empty() ? "no extension function " + std::to_string(id) + " among the game's function names" : m_ExtError);
		}

		// Up to `limit` user variables from the VARI chunk of the loaded data.win image (bytecode 15+:
		// 12-byte header, then 20-byte entries {name chars offset, instance type, var id, occurrences,
		// first address}), each with the slot the runner gave it (GetVariableSlot finds, without
		// allocating, every name the runner registered at load).
		bool KnownUserVariables(std::vector<std::pair<std::string, int32_t>>& out, size_t limit)
		{
			const uint8_t* vari = nullptr;
			uint32_t variLen = 0;
			if (!FindChunk("VARI", vari, variLen)) return false;
			if (variLen < 12 + 20) return Fail("no VARI chunk in the data.win image");
			RValue global;
			{
				CInstance* g = nullptr;
				m_Yytk->GetGlobalInstance(&g);
				global = RValue(g);
			}
			for (uint32_t o = 12; o + 20 <= variLen && out.size() < limit; o += 20)
			{
				const int32_t inst = *(const int32_t*)(vari + o + 4);
				std::string name;
				if (inst == -6 || !ImageString(*(const uint32_t*)(vari + o), 128, name)) continue;   // built-ins are not in the user table
				size_t builtin = 0;
				if (AurieSuccess(m_Yytk->GetBuiltinVariableIndex(name, builtin))) continue;
				int32_t id = -1;
				if (!AurieSuccess(m_Yytk->GetVariableSlot(global, name.c_str(), id)) || id < kScriptIdBase) continue;
				out.push_back({ name, id - kScriptIdBase });
			}
			if (out.size() < 3) return Fail("fewer than 3 user variables in VARI");
			return true;
		}
	};
}
