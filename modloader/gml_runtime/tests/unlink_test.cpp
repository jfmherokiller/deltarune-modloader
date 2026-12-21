// Host unit test for gmlo_unlink.hpp / gmlo_object.hpp (live decompilation, ROADMAP 68).
//   g++ -std=c++20 -I modloader/include modloader/gml_runtime/tests/unlink_test.cpp -o unlink_test
//   ./unlink_test compiler/fixtures
// SYNTHETIC inputs only: the .gmlo fixtures are GmlObjectCompiler output for the repository's own
// test snippets (no game code). Each object is "linked" with a fake id table the way the runner
// links (variable: reference bits | id, function: id, string: index), then unlinked with the same
// table reversed; the result must be the object again. Malformed buffers must be refused.
#include <gmlo_unlink.hpp>
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

namespace fs = std::filesystem;
static int g_Failed = 0, g_Checks = 0;
#define CHECK(cond, ...) do { ++g_Checks; if (!(cond)) { ++g_Failed; printf("FAIL %s:%d: %s ", __FILE__, __LINE__, #cond); printf(__VA_ARGS__); printf("\n"); } } while (0)

// The fake runner: ids handed out on first use, like the runner's find-or-allocate tables.
struct FakeRunner : gmlo::UnlinkNames
{
	std::map<std::string, int32_t> builtinVar, userVar, builtinFn, script;
	std::map<std::string, uint32_t> strings;
	std::map<int32_t, std::string> varName, fnName;
	std::map<uint32_t, std::string> stringText;
	int32_t VarId(const std::string& n, bool builtin)
	{
		auto& m = builtin ? builtinVar : userVar;
		auto it = m.find(n);
		if (it != m.end()) return it->second;
		int32_t id = builtin ? (int32_t)builtinVar.size() : gmlo::kScriptIdBase + (int32_t)userVar.size();
		m[n] = id; varName[id] = n;
		return id;
	}
	int32_t FnId(const std::string& n)
	{
		bool isScript = n.rfind("gml_Script_", 0) == 0;
		auto& m = isScript ? script : builtinFn;
		auto it = m.find(n);
		if (it != m.end()) return it->second;
		int32_t id = isScript ? gmlo::kScriptIdBase + 500 + (int32_t)script.size() : 7 + (int32_t)builtinFn.size();
		m[n] = id; fnName[id] = n;
		return id;
	}
	uint32_t StrId(const std::string& s)
	{
		auto it = strings.find(s);
		if (it != strings.end()) return it->second;
		uint32_t id = 40 + (uint32_t)strings.size();
		strings[s] = id; stringText[id] = s;
		return id;
	}
	bool Variable(int32_t id, std::string& name) override { auto it = varName.find(id); if (it == varName.end()) return false; name = it->second; return true; }
	bool Function(int32_t id, std::string& name) override { auto it = fnName.find(id); if (it == fnName.end()) return false; name = it->second; return true; }
	bool String(uint32_t index, std::string& text) override { auto it = stringText.find(index); if (it == stringText.end()) return false; text = it->second; return true; }
};

static std::string Read(const fs::path& p) { std::ifstream f(p, std::ios::binary); std::stringstream s; s << f.rdbuf(); return s.str(); }

// Links `obj` against `rt` (what the runner does to its operands).
static std::vector<uint32_t> FakeLink(const gmlo::Object& obj, FakeRunner& rt, std::vector<gmlo::UnlinkChild>& children)
{
	std::vector<uint32_t> code = obj.code;
	for (auto& c : obj.children) children.push_back({ c, rt.FnId(c.name) });
	for (auto& r : obj.relocs)
	{
		uint32_t& op = code[r.offset / 4 + 1];
		if (r.kind == "var") op = (op & 0xF8000000u) | ((uint32_t)rt.VarId(r.name, r.instType == -6) & 0x07FFFFFFu);
		else if (r.kind == "func") op = gmlo::IsPushRef(code[r.offset / 4]) ? (op & 0xFF000000u) | ((uint32_t)rt.FnId(r.name) & 0xFFFFFFu) : (uint32_t)rt.FnId(r.name);
		else op = rt.StrId(r.name);
	}
	return code;
}

static std::vector<uint32_t> ZeroStrings(const gmlo::Object& o)
{
	std::vector<uint32_t> c = o.code;
	for (auto& r : o.relocs) if (r.kind == "string") c[r.offset / 4 + 1] = 0;
	return c;
}

static void RoundTrip(const fs::path& file)
{
	gmlo::Object obj; std::string err;
	CHECK(gmlo::Parse(Read(file), obj, err), "%s: %s", file.string().c_str(), err.c_str());
	CHECK(gmlo::ToText(obj) == [&] { gmlo::Object again; std::string e; gmlo::Parse(gmlo::ToText(obj), again, e); return gmlo::ToText(again); }(),
		"%s: ToText/Parse round trip", file.string().c_str());
	FakeRunner rt;
	std::vector<gmlo::UnlinkChild> children;
	std::vector<uint32_t> linked = FakeLink(obj, rt, children);
	gmlo::UnlinkInput in{ obj.name, obj.locals, obj.args, linked.data(), linked.size(), children };
	gmlo::Object back;
	bool ok = gmlo::Unlink(in, rt, back, err);
	CHECK(ok, "%s: %s", file.string().c_str(), err.c_str());
	if (!ok) return;
	CHECK(ZeroStrings(back) == ZeroStrings(obj), "%s: code differs after unlink", file.string().c_str());
	// Function values of built-ins are integers at run time: not expected back as relocations.
	std::vector<gmlo::Reloc> expect;
	for (auto& r : obj.relocs)
	{
		const uint8_t op = (uint8_t)(obj.code[r.offset / 4] >> 24);
		if (r.kind == "func" && op == gmlo::kOpPush && r.name.rfind("gml_Script_", 0) != 0) continue;
		expect.push_back(r);
	}
	CHECK(back.relocs.size() == expect.size(), "%s: %zu relocations, expected %zu", file.string().c_str(), back.relocs.size(), expect.size());
	if (back.relocs.size() != expect.size() && getenv("UNLINK_DEBUG"))
		for (auto& r : back.relocs) printf("  got %u %s %s\n", r.offset, r.kind.c_str(), r.name.c_str());
	for (size_t i = 0; i < std::min(back.relocs.size(), expect.size()); i++)
	{
		const auto &a = back.relocs[i], &b = expect[i];
		CHECK(a.offset == b.offset && a.kind == b.kind && a.name == b.name, "%s: reloc %zu is %u %s %s, expected %u %s %s",
			file.string().c_str(), i, a.offset, a.kind.c_str(), a.name.c_str(), b.offset, b.kind.c_str(), b.name.c_str());
		// The VARI instance type is bookkeeping (only local matters to the linker); the instruction
		// says self for some built-ins UndertaleModLib registers as built-in and vice versa, and for
		// static variables reached through the stack (pushi -16; pop [stacktop]).
		const auto selfish = [](int t) { return t == -1 || t == -6 || t == -16 || t >= 0; };
		if (a.kind == "var")
			CHECK(a.instType == b.instType || (selfish(a.instType) && selfish(b.instType)), "%s: %s instance type %d, expected %d",
				file.string().c_str(), a.name.c_str(), a.instType, b.instType);
	}
	CHECK(back.children.size() == obj.children.size(), "%s: children", file.string().c_str());
}

static void Malformed()
{
	FakeRunner rt;
	std::string err;
	gmlo::Object out;
	rt.VarId("hp", false);
	const int32_t hp = rt.userVar["hp"];
	const int32_t fn = rt.FnId("show_debug_message");
	const uint32_t s = rt.StrId("hello \"world\"\n");
	// push.s "..."; call.i show_debug_message(1); popz.v; pushglb.v global.hp; pop.v.v self.hp; exit.i
	std::vector<uint32_t> good = { 0xC0060000, s, 0xD9020001, (uint32_t)fn, 0x9E050000,
		0xC205FFFB, 0xA0000000u | (uint32_t)hp, 0x4555FFFF, 0xA0000000u | (uint32_t)hp, 0x9D020000 };
	gmlo::UnlinkInput in{ "gml_Object_obj_test_Step_0", 1, 0, good.data(), good.size(), {} };
	CHECK(gmlo::Unlink(in, rt, out, err), "good buffer: %s", err.c_str());
	CHECK(out.relocs.size() == 4, "relocs %zu", out.relocs.size());
	if (out.relocs.size() == 4)
	{
		CHECK(out.relocs[0].kind == "string" && out.relocs[0].name == "hello \"world\"\n", "string");
		CHECK(out.relocs[1].kind == "func" && out.relocs[1].name == "show_debug_message", "func");
		CHECK(out.relocs[2].kind == "var" && out.relocs[2].name == "hp" && out.relocs[2].instType == -5, "global var");
		CHECK(out.relocs[3].kind == "var" && out.relocs[3].instType == -1, "self var");
	}
	CHECK(out.code[3] == 0 && out.code[6] == 0xA0000000u, "operands opened");
	// the text form survives escapes
	gmlo::Object again;
	CHECK(gmlo::Parse(gmlo::ToText(out), again, err) && again.relocs[0].name == out.relocs[0].name, "escaped string round trip");

	auto refuse = [&](std::vector<uint32_t> code, const char* what, std::vector<gmlo::UnlinkChild> children = {}) {
		gmlo::UnlinkInput bad{ "gml_Object_obj_test_Step_0", 0, 0, code.data(), code.size(), children };
		err.clear();
		CHECK(!gmlo::Unlink(bad, rt, out, err) && !err.empty(), "%s was accepted", what);
	};
	refuse(std::vector<uint32_t>(good.begin(), good.end() - 2), "truncated operand");
	refuse({ 0xC0060000 }, "push.s without operand");
	refuse({}, "empty buffer");
	refuse({ 0x01000000 }, "unknown opcode");
	refuse({ 0xB6000005, 0x9D020000 }, "branch past the end");
	refuse({ 0xB67FFFFFu, 0x9D020000 }, "branch before the start");
	refuse({ 0xC0020000, 5, 0xB67FFFFFu, 0x9D020000 }, "branch into an operand");
	refuse({ 0xC0050000 | 0xFFFF, 0xA0000000u | 0x07000000u, 0x9D020000 }, "unknown variable id");
	refuse({ 0xD9020000, 99999, 0x9D020000 }, "unknown function id");
	refuse({ 0xC0060000, 7, 0x9D020000 }, "unknown string index");
	refuse({ 0xC0020000, 5, 0x9D020000 }, "child inside an operand", { { { "gml_Script_x", 4, 0, 0, false }, gmlo::kScriptIdBase + 1 } });
	refuse({ 0x9D020000 }, "child past the end", { { { "gml_Script_x", 8, 0, 0, false }, gmlo::kScriptIdBase + 1 } });
	// an extension function (500000 + EXTN function ID) is called by name, like a built-in
	static_assert(gmlo::IsScriptFunctionId(gmlo::kScriptIdBase) && !gmlo::IsScriptFunctionId(gmlo::kExtensionIdBase + 3) &&
		!gmlo::IsScriptFunctionId(gmlo::kScriptIdBase - 1));
	{
		rt.fnName[gmlo::kExtensionIdBase + 3] = "ext_fixture_sync";
		std::vector<uint32_t> ext = { 0xD9020000, (uint32_t)(gmlo::kExtensionIdBase + 3), 0x9D020000 };
		gmlo::UnlinkInput ei{ "gml_GlobalScript_ext_fixture", 0, 0, ext.data(), ext.size(), {} };
		CHECK(gmlo::Unlink(ei, rt, out, err), "%s", err.c_str());
		CHECK(out.relocs.size() == 1 && out.relocs[0].kind == "func" && out.relocs[0].name == "ext_fixture_sync", "extension call");
	}
	// a literal integer that is not followed by conv.i.v stays an integer, even in script range
	rt.FnId("gml_Script_scr_lookalike");
	const int32_t lookalike = rt.script["gml_Script_scr_lookalike"];
	std::vector<uint32_t> lit = { 0xC0020000, (uint32_t)lookalike, 0x9E020000, 0xC0020000, (uint32_t)lookalike, gmlo::kConvIV, 0x9E050000, 0x9D020000 };
	gmlo::UnlinkInput li{ "gml_Object_obj_test_Step_0", 0, 0, lit.data(), lit.size(), {} };
	CHECK(gmlo::Unlink(li, rt, out, err), "%s", err.c_str());
	CHECK(out.relocs.size() == 1 && out.relocs[0].offset == 12 && out.relocs[0].name == "gml_Script_scr_lookalike", "function value only before conv.i.v");
	CHECK(out.code[1] == (uint32_t)lookalike, "plain literal kept");
	// ... and stored straight into a variable (f = scr_x; compiles to push.i; pop.v.i)
	std::vector<uint32_t> store = { 0xC0020000, (uint32_t)lookalike, 0x4525FFF9, 0xA0000000u | (uint32_t)hp, 0x9D020000 };
	gmlo::UnlinkInput si{ "gml_Object_obj_test_Step_0", 1, 0, store.data(), store.size(), {} };
	CHECK(gmlo::Unlink(si, rt, out, err), "%s", err.c_str());
	CHECK(out.relocs.size() == 2 && out.relocs[0].kind == "func" && out.relocs[0].name == "gml_Script_scr_lookalike", "function value stored in a variable");
}

int main(int argc, char** argv)
{
	// --unlink <in dir> <out dir>: link every .gmlo in <in dir> against the fake runner and write
	// the unlinked objects to <out dir> (compiler/tests/test_gml_decompile.py decompiles them: the
	// native text form must be what the managed decompiler reads).
	if (argc == 4 && std::string(argv[1]) == "--unlink")
	{
		int n = 0;
		for (auto& e : fs::directory_iterator(argv[2]))
		{
			if (e.path().extension() != ".gmlo") continue;
			gmlo::Object obj, back; std::string err;
			if (!gmlo::Parse(Read(e.path()), obj, err)) { printf("%s: %s\n", e.path().string().c_str(), err.c_str()); return 1; }
			FakeRunner rt;
			std::vector<gmlo::UnlinkChild> children;
			std::vector<uint32_t> linked = FakeLink(obj, rt, children);
			gmlo::UnlinkInput in{ obj.name, obj.locals, obj.args, linked.data(), linked.size(), children };
			if (!gmlo::Unlink(in, rt, back, err)) { printf("%s: %s\n", e.path().string().c_str(), err.c_str()); return 1; }
			std::ofstream(fs::path(argv[3]) / e.path().filename(), std::ios::binary) << gmlo::ToText(back);
			n++;
		}
		printf("unlinked %d objects\n", n);
		return n ? 0 : 1;
	}
	fs::path fixtures = argc > 1 ? argv[1] : "compiler/fixtures";
	int files = 0;
	for (const char* dir : { "function_decls/objects_vm", "function_decls/objects_yyc", "runtime_link/objects" })
	{
		if (!fs::exists(fixtures / dir)) continue;
		for (auto& e : fs::directory_iterator(fixtures / dir))
			if (e.path().extension() == ".gmlo") { RoundTrip(e.path()); files++; }
	}
	CHECK(files >= 10, "only %d fixture objects found under %s", files, fixtures.string().c_str());
	Malformed();
	printf("unlink_test: %d objects, %d checks, %d failed\n", files, g_Checks, g_Failed);
	return g_Failed ? 1 : 0;
}
