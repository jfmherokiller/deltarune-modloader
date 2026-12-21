// gmlo_unlink.hpp - linked VM bytecode back to a linkable object (live decompilation, ROADMAP 68).
//
// The runner rewrites every reference operand when it loads code (compiler/RUNTIME_COMPILER.md,
// "Load-time operand fixup"), and gmlo::Linker does the same for runtime GML. Unlink is the
// inverse: given bytecode as the VM runs it, it lists each reference operand by name, giving the
// same .gmlo form GmlObjectCompiler writes (gmlo_object.hpp), which the managed decompiler
// (compiler/GmlObjectCompiler/ObjectDecompiler.cs) turns into GML. The names come from an
// UnlinkNames: in game the runner's own tables (gml_runtime's RunnerNames), in tests a fake.
//
// What the operand words hold, and what Unlink makes of them:
//   pop / push.v / pushloc / pushglb / pushbltn   (bits 0xF8000000 = reference type) | variable id
//       -> reloc var <instance type> <name>; the operand keeps only the reference type, as in a .gmlo
//   push.s                                        runtime string index -> reloc string <text>
//   call.i                                        function id (built-in routine, or 100000 + script
//                                                 index) -> reloc func <name>; operand 0
//   push.i <n> before conv.i.v / pop.v.i          a function value: on GMLv2 runners before 2024.2 a
//       function reference is a plain integer at run time, indistinguishable from a literal. It is
//       taken for a function when <n> is the script id of one of this code's own child entries
//       (function declarations, struct literals), or when <n> is 100000 + a script index and the
//       next instruction converts it to a variable (an argument or expression) or stores it in
//       one (`f = scr_x;` is push.i; pop.v.i, byte for byte the same as `f = 100503;`). Either
//       way the meaning is kept: the recompiled reference links to the same id in this process.
//       Built-in functions used as values stay integers (same value, same behaviour).
// Branches, immediates and opcodes are not touched. The input is validated instruction by
// instruction (known opcodes, operand inside the buffer, branch targets on instruction starts,
// child entries on instruction starts); anything else is refused with an error, never guessed.
// Platform independent (host unit tests: modloader/gml_runtime/tests/unlink_test.cpp).
#pragma once
#include "gmlo_object.hpp"
#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>

namespace gmlo
{
	// id -> name answers. Production: the runner's tables; tests: a fake.
	constexpr uint32_t kPopVI = 0x45250000u;   // pop.v.i (store an int into a variable), instance type in the low half

	struct UnlinkNames
	{
		virtual ~UnlinkNames() = default;
		// A variable operand id: a built-in variable index (< 100000) or 100000 + user slot.
		virtual bool Variable(int32_t id, std::string& name) = 0;
		// A function id: a built-in routine index (< 100000) or 100000 + script index.
		virtual bool Function(int32_t id, std::string& name) = 0;
		// A runtime string index (push.s operand).
		virtual bool String(uint32_t index, std::string& text) = 0;
	};

	// A child entry of the code (a declared function) and the script id its references use.
	struct UnlinkChild
	{
		Child child;
		int32_t scriptId = -1;
	};

	struct UnlinkInput
	{
		std::string name;
		uint32_t locals = 0, args = 0;
		const uint32_t* code = nullptr;   // a copy, never the runner's live buffer
		size_t words = 0;
		std::vector<UnlinkChild> children;
	};

	constexpr size_t kUnlinkMaxWords = 1u << 20;   // 4 MiB of bytecode

	// The bytecode 15+ opcodes (UndertaleModLib Opcode).
	inline bool KnownOpcode(uint8_t op)
	{
		switch (op)
		{
		case 0x07: case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x0E:
		case 0x0F: case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: case 0x15:
		case 0x45: case 0x84: case 0x86: case 0x99: case 0x9C: case 0x9D: case 0x9E:
		case 0xB6: case 0xB7: case 0xB8: case 0xBA: case 0xBB:
		case 0xC0: case 0xC1: case 0xC2: case 0xC3: case 0xD9: case 0xFF:
			return true;
		}
		return false;
	}

	// The .gmlo instance type of a variable reference: the instruction's own instance type for
	// local, global, built-in and static; self (-1) for everything else (instance and object
	// accesses, other, stack-top), as UndertaleModLib's VARI uses. `argument`, `argument0`..
	// are registered as built-in (-6) there although the instruction says self.
	inline int UnlinkInstanceType(uint32_t first, const std::string& name)
	{
		const int16_t inst = (int16_t)(first & 0xFFFF);
		if (inst == -7 || inst == -5 || inst == -6 || inst == -16) return inst;
		if (name.rfind("argument", 0) == 0 && name != "argument_count" &&
			std::all_of(name.begin() + 8, name.end(), [](char c) { return c >= '0' && c <= '9'; }))
			return -6;
		return -1;
	}

	inline bool Unlink(const UnlinkInput& in, UnlinkNames& names, Object& out, std::string& err)
	{
		out = Object{};
		if (!in.code || in.words == 0) { err = "no bytecode"; return false; }
		if (in.words > kUnlinkMaxWords) { err = "bytecode too large (" + std::to_string(in.words * 4) + " bytes)"; return false; }
		const uint32_t* code = in.code;
		const size_t n = in.words;
		// 1. instruction starts; every instruction known and inside the buffer
		std::vector<uint8_t> start(n + 1, 0);
		for (size_t i = 0; i < n;)
		{
			const uint32_t w = code[i];
			if (!KnownOpcode((uint8_t)(w >> 24)))
			{
				char b[64];
				snprintf(b, sizeof(b), "unknown opcode 0x%02x at byte %zu", (unsigned)(w >> 24), i * 4);
				err = b;
				return false;
			}
			const uint32_t len = InstrWords(w);
			if (i + len > n) { err = "instruction at byte " + std::to_string(i * 4) + " runs past the end (truncated buffer)"; return false; }
			start[i] = 1;
			i += len;
		}
		start[n] = 1;   // a branch may target the end
		// 2. branches and child entries land on instruction starts
		for (size_t i = 0; i < n; i += InstrWords(code[i]))
		{
			const uint32_t w = code[i];
			if (!IsBranch(w) || (w & 0xFFFFFF) == 0xF00000) continue;
			const int64_t target = (int64_t)i + BranchWords(w);
			if (target < 0 || target > (int64_t)n || !start[(size_t)target])
			{ err = "branch at byte " + std::to_string(i * 4) + " leaves the code or splits an instruction"; return false; }
		}
		std::unordered_map<int32_t, const Child*> childById;
		for (const auto& c : in.children)
		{
			if (c.child.offset % 4 || c.child.offset / 4 >= n || !start[c.child.offset / 4])
			{ err = "child " + c.child.name + " does not start on an instruction"; return false; }
			if (c.child.name.empty() || c.child.name.find_first_of(" \r\n\t") != std::string::npos)
			{ err = "bad child name"; return false; }
			if (c.scriptId >= kScriptIdBase) childById[c.scriptId] = &c.child;
		}
		// 3. operands
		out.name = in.name;
		out.locals = in.locals;
		out.args = in.args;
		out.code.assign(code, code + n);
		for (const auto& c : in.children) out.children.push_back(c.child);
		auto bad = [&](const char* what, size_t i, int64_t value) {
			err = std::string("unknown ") + what + " " + std::to_string(value) + " at byte " + std::to_string(i * 4);
			return false;
		};
		for (size_t i = 0; i < n; i += InstrWords(code[i]))
		{
			const uint32_t w = code[i];
			const uint8_t op = (uint8_t)(w >> 24);
			const uint32_t type = (w >> 16) & 0xF;
			if (InstrWords(w) < 2) continue;
			const uint32_t operand = code[i + 1];
			const uint32_t at = (uint32_t)(i * 4);
			std::string name;
			const bool varRef = op == 0x45 || ((op == 0xC0 || op == 0xC1 || op == 0xC2 || op == 0xC3) && type == 5);
			if (varRef)
			{
				const int32_t id = (int32_t)(operand & 0x07FFFFFFu);
				if (!names.Variable(id, name) || name.empty()) return bad("variable id", i, id);
				out.relocs.push_back({ at, "var", name, UnlinkInstanceType(w, name) });
				out.code[i + 1] = operand & 0xF8000000u;
			}
			else if (op == 0xC0 && type == kTypeString)
			{
				if (!names.String(operand, name)) return bad("string index", i, operand);
				out.relocs.push_back({ at, "string", name, 0 });
			}
			else if (op == kOpCall)
			{
				if (auto it = childById.find((int32_t)operand); it != childById.end()) name = it->second->name;
				else if (!names.Function((int32_t)operand, name) || name.empty()) return bad("function id", i, (int32_t)operand);
				out.relocs.push_back({ at, "func", name, 0 });
				out.code[i + 1] = 0;
			}
			else if (op == 0xC0 && type == kTypeInt32)
			{
				const int32_t v = (int32_t)operand;
				if (auto it = childById.find(v); it != childById.end()) name = it->second->name;
				else if (v >= kScriptIdBase && i + 2 < n && (code[i + 2] == kConvIV || (code[i + 2] & 0xFFFF0000u) == kPopVI) &&
					names.Function(v, name) && name.rfind("gml_Script_", 0) == 0) {}
				else name.clear();
				if (!name.empty())
				{
					out.relocs.push_back({ at, "func", name, 0 });
					out.code[i + 1] = 0;
				}
			}
			else if (IsPushRef(w))
			{
				// pushref (GMS 2024+): (asset type << 24) | id. A function's id is 100000 + script
				// index (the linker writes the low 24 bits); smaller ids are asset references
				// (sprites, objects, ...), which keep their value.
				const int32_t v = (int32_t)(operand & 0x00FFFFFFu);
				if (v >= kScriptIdBase)
				{
					if (auto it = childById.find(v); it != childById.end()) name = it->second->name;
					else if (!names.Function(v, name) || name.empty()) return bad("function id", i, v);
					out.relocs.push_back({ at, "func", name, 0 });
					out.code[i + 1] = operand & 0xFF000000u;
				}
			}
			// other extended operands keep their value
		}
		return true;
	}
}
