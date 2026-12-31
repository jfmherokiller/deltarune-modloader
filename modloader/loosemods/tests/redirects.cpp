// Native tests for source/Redirects.hpp: build.sh test
#include "../source/Redirects.hpp"
#include <cstdio>

static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::printf("FAILED line %d: %s\n", __LINE__, #x); failures++; } } while (0)

struct R { std::string target, substitute; bool exists; };

int main()
{
	std::string t, s;
	CHECK(redirects::ParseLine("gml_Object_a_Step_0 = gml_Object_b_Step_0\r\n", t, s));
	CHECK(t == "gml_Object_a_Step_0" && s == "gml_Object_b_Step_0");
	CHECK(redirects::ParseLine("\xEF\xBB\xBFgml_Script_x=gml_Script_y # note\n", t, s));
	CHECK(t == "gml_Script_x" && s == "gml_Script_y");
	for (const char* bad : { "", "\n", "# a = b\n", "\xEF\xBB\xBF# a = b\n", "no equals\n", "a =\n", " = b\n", "\xEF\xBB\xBF" })
		CHECK(!redirects::ParseLine(bad, t, s));

	std::vector<R> list = { { "ev", "first", true }, { "other", "o", true }, { "ev", "second", true }, { "ev", "gone", false } };
	auto pick = [&](const char* name) {
		R* r = redirects::Pick(list, [&](R& x) { return x.target == name; }, [](R& x) { return x.exists; });
		return r ? r->substitute : std::string("none");
	};
	CHECK(pick("ev") == "second");      // later mod wins; an unusable one falls back
	list[3].exists = true;
	CHECK(pick("ev") == "gone");
	CHECK(pick("other") == "o");
	CHECK(pick("missing") == "none");
	for (R& r : list) r.exists = false;
	CHECK(pick("ev") == "none");

	std::printf(failures ? "%d redirect check(s) failed\n" : "redirect tests passed\n", failures);
	return failures != 0;
}
