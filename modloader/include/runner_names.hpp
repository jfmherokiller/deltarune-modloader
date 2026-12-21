// runner_names.hpp - the running game's id -> name tables, for unlinking live bytecode
// (gmlo_unlink.hpp, ROADMAP 68). Game thread only; read-only (nothing is allocated in the runner).
//
//   variable  id < 100000: the built-in variable table (YYTK GetBuiltinVariableInformation).
//             id >= 100000: the runner's user variable name table, char*[slot] with an int32 count
//             right before the pointer (DELTARUNE 2023.6: g_UserVarNames / g_UserVarNameCount,
//             read by Variable_GetName; RE/10 "Variable names"). Found by value: the qword in the
//             exe's data sections whose array holds, at each known slot, that variable's name. The
//             known (name, slot) pairs are user variables listed in the VARI chunk of the runner's
//             loaded data.win image (RunnerStrings finds the image), whose ids YYTK GetVariableSlot
//             returns without allocating (the runner registered every VARI name at load).
//   function  id < 100000: the runner's built-in function table (the_functions: RFunction[] of 24
//             bytes {char*, routine, argc, usage} or 80 bytes {char[64], routine, ...}), found by
//             value from routines whose index and address YYTK reports; every answer is checked
//             back with GetNamedRoutineIndex. id >= 100000: the script table (GetScriptData,
//             CScript::m_Name).
//   string    the runner's string table (RunnerStrings::Text).
// A layout that does not verify is reported, never guessed.
#pragma once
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
			if (!DiscoverVariables()) return false;
			const int32_t slot = id - kScriptIdBase;
			if (slot >= *m_VarCount) return Fail("variable id " + std::to_string(id) + " beyond the name table (" + std::to_string(*m_VarCount) + ")");
			const char* const* names = *m_VarNames;
			if (!Readable(names + slot, 8)) return Fail("variable name table not readable");
			return CString(names[slot], name);
		}

		bool Function(int32_t id, std::string& name) override
		{
			if (id < 0) return Fail("negative function id");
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

		bool DiscoverVariables()
		{
			if (m_VarNames) return true;
			if (m_VarTried) return Fail(m_VarError);
			m_VarTried = true;
			std::vector<std::pair<std::string, int32_t>> known;
			if (!KnownUserVariables(known)) { m_VarError = "variable names: " + error; return false; }
			int32_t maxSlot = 0;
			for (auto& k : known) maxSlot = (std::max)(maxSlot, k.second);
			for (auto& [b, e] : ExeDataSections())
				for (auto* p = b + 1; p < e && !m_VarNames; p++)
				{
					const char* const* names = (const char* const*)*p;
					if (!Readable(names, (maxSlot + 1) * 8ull)) continue;
					const int32_t count = *(const int32_t*)((const uint8_t*)p - 4);
					if (count <= maxSlot || count > 10000000) continue;
					bool ok = true;
					for (size_t i = 0; ok && i < known.size(); i++)
					{
						const char* s = names[known[i].second];
						ok = s && Readable(s, known[i].first.size() + 1) && strcmp(s, known[i].first.c_str()) == 0;
					}
					if (ok) { m_VarNames = (const char* const**)p; m_VarCount = (const int32_t*)((const uint8_t*)p - 4); }
				}
			if (!m_VarNames) { m_VarError = "the runner's variable name table was not found (an unknown layout)"; return Fail(m_VarError); }
			return true;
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
		bool m_VarTried = false, m_FnTried = false;
		std::string m_VarError, m_FnError;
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

		// Up to 12 user variables from the VARI chunk of the loaded data.win image (bytecode 15+:
		// 12-byte header, then 20-byte entries {name chars offset, instance type, var id, occurrences,
		// first address}), each with the id the runner gave it.
		bool KnownUserVariables(std::vector<std::pair<std::string, int32_t>>& out)
		{
			if (!m_Strings.Discover()) return Fail(m_Strings.error);
			const uint8_t* form = (const uint8_t*)m_Strings.Image();
			const uint32_t size = *(const uint32_t*)(form + 4);
			const uint8_t* vari = nullptr;
			uint32_t variLen = 0;
			for (uint32_t o = 8; o + 8 <= size + 8;)
			{
				const uint32_t len = *(const uint32_t*)(form + o + 4);
				if (memcmp(form + o, "VARI", 4) == 0) { vari = form + o + 8; variLen = len; break; }
				o += 8 + len;
			}
			if (!vari || variLen < 12 + 20) return Fail("no VARI chunk in the data.win image");
			RValue global;
			{
				CInstance* g = nullptr;
				m_Yytk->GetGlobalInstance(&g);
				global = RValue(g);
			}
			for (uint32_t o = 12; o + 20 <= variLen && out.size() < 12; o += 20)
			{
				const uint32_t nameAt = *(const uint32_t*)(vari + o);
				const int32_t inst = *(const int32_t*)(vari + o + 4);
				if (inst == -6 || nameAt < 4 || nameAt >= size + 8) continue;   // built-ins are not in the user table
				const uint32_t len = *(const uint32_t*)(form + nameAt - 4);
				if (len == 0 || len > 128 || nameAt + len > size + 8) continue;
				std::string name((const char*)form + nameAt, len);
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
