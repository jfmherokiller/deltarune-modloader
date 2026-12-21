// gmlo_object.hpp - the GML linkable object (.gmlo) and its bytecode helpers, platform independent.
//
// A linkable object is bytecode whose reference operands are open, plus a relocation table that
// names them (var / func / string). compiler/GmlObjectCompiler writes them from GML
// (GmlObject.ToText); gmlo_link.hpp links them into the running game; gmlo_unlink.hpp makes one
// back out of bytecode the runner has already linked (live decompilation, ROADMAP 68). Format:
// compiler/RUNTIME_COMPILER.md, "Linkable objects". No Windows or YYToolkit dependency, so the
// parser, the writer and the unlinker build and run in host unit tests.
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace gmlo
{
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

	// The inverse of Unescape, as GmlObject.Escape writes it.
	inline std::string Escape(const std::string& s)
	{
		std::string o;
		for (char c : s)
		{
			if (c == '\\') o += "\\\\";
			else if (c == '\n') o += "\\n";
			else if (c == '\r') o += "\\r";
			else if (c == '\t') o += "\\t";
			else o += c;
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

	// The text form (GmlObject.ToText): version 2 only when the object has children.
	inline std::string ToText(const Object& obj)
	{
		std::string t = obj.children.empty() ? "GMLO 1\n" : "GMLO 2\n";
		t += "name " + obj.name + "\nlocals " + std::to_string(obj.locals) + "\nargs " + std::to_string(obj.args) + "\n";
		for (auto& c : obj.children)
			t += "child " + std::to_string(c.offset) + " " + std::to_string(c.locals) + " " + std::to_string(c.args) + " " +
				(c.constructor ? "1 " : "0 ") + c.name + "\n";
		t += "code";
		char w[12];
		for (uint32_t word : obj.code) { snprintf(w, sizeof(w), " %08x", word); t += w; }
		t += "\n";
		for (auto& r : obj.relocs)
			t += r.kind == "var" ? "reloc " + std::to_string(r.offset) + " var " + std::to_string(r.instType) + " " + r.name + "\n"
				: "reloc " + std::to_string(r.offset) + " " + r.kind + " " + Escape(r.name) + "\n";
		t += "end\n";
		return t;
	}

	// ---- bytecode helpers (bytecode 15+ encoding) -------------------------------------------

	constexpr uint8_t kOpCall = 0xD9, kOpPush = 0xC0;
	constexpr uint32_t kTypeInt32 = 2, kTypeString = 6;
	constexpr uint32_t kPushI32 = 0xC0020000;   // push.i <imm32>
	constexpr uint32_t kConvIV = 0x07520000;    // conv.i.v
	constexpr uint32_t kConvSV = 0x07560000;    // conv.s.v
	constexpr uint32_t kRetV = 0x9C050000;      // ret.v
	constexpr int kScriptIdBase = 100000;      // function ids: 100000 + script index
	constexpr int kExtensionIdBase = 500000;   // function ids: 500000 + EXTN function ID (RE/04)
	// Built-in routines (< 100000) and extension functions (>= 500000) are both called by name with
	// no script behind them; only the ids in between index the script table.
	constexpr bool IsScriptFunctionId(int id) { return id >= kScriptIdBase && id < kExtensionIdBase; }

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
}
