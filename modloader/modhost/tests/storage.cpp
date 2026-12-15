// Tests for the mod storage rules (source/Storage.cpp; no game needed). Built and run by
// modhost/build.sh test.
#include "../source/Storage.hpp"
#include <cstdio>
#include <string>

using namespace modhost::storage;

static int g_Failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_Failures++; } } while (0)

int main()
{
	// Valid ids
	CHECK(IsValidModId("DialogueBacklog"));
	CHECK(IsValidModId("example.hello"));
	CHECK(IsValidModId("My Mod-2_x"));
	CHECK(IsValidModId(std::string(64, 'a')));

	// Rejected: traversal, separators, drive letters, odd edges, devices, non-ASCII
	CHECK(!IsValidModId(""));
	CHECK(!IsValidModId("."));
	CHECK(!IsValidModId(".."));
	CHECK(!IsValidModId("..\\x"));
	CHECK(!IsValidModId("a/b"));
	CHECK(!IsValidModId("a\\b"));
	CHECK(!IsValidModId("C:"));
	CHECK(!IsValidModId("C:x"));
	CHECK(!IsValidModId(".hidden"));
	CHECK(!IsValidModId("trailing."));
	CHECK(!IsValidModId(" lead"));
	CHECK(!IsValidModId("trail "));
	CHECK(!IsValidModId(std::string(65, 'a')));
	CHECK(!IsValidModId("CON"));
	CHECK(!IsValidModId("nul"));
	CHECK(!IsValidModId("nul.txt"));
	CHECK(!IsValidModId("COM1"));
	CHECK(!IsValidModId("lpt9.log"));
	CHECK(IsValidModId("COM10"));
	CHECK(IsValidModId("console"));
	CHECK(!IsValidModId("a*b"));
	CHECK(!IsValidModId("a\"b"));
	CHECK(!IsValidModId("caf\xC3\xA9"));
	CHECK(!IsValidModId(std::string("a\0b", 3)));

	// Paths
	const std::wstring root = L"C:\\Games\\DELTARUNE\\mods";
	CHECK(BuildPath(root, "Mod", Kind::Config) == L"C:\\Games\\DELTARUNE\\mods\\config\\Mod.ini");
	CHECK(BuildPath(root, "Mod", Kind::Data) == L"C:\\Games\\DELTARUNE\\mods\\data\\Mod\\");
	CHECK(BuildPath(root, "Mod", Kind::Logs) == L"C:\\Games\\DELTARUNE\\mods\\data\\Mod\\logs\\");
	CHECK(BuildPath(root, "..", Kind::Data).empty());
	CHECK(BuildPath(L"", "Mod", Kind::Data).empty());

	// Sandbox pass-through
	CHECK(IsStoragePath(root, L"C:\\Games\\DELTARUNE\\mods\\config\\Mod.ini"));
	CHECK(IsStoragePath(root, L"c:\\games\\deltarune\\MODS\\Config\\Mod.ini"));   // case-insensitive
	CHECK(IsStoragePath(root, L"C:\\Games\\DELTARUNE\\mods\\data\\Mod\\logs\\a.txt"));
	CHECK(IsStoragePath(root, L"C:\\Games\\DELTARUNE\\mods\\data\\Mod\\"));        // directory_create
	CHECK(IsStoragePath(root, L"C:\\Games\\DELTARUNE\\mods\\data\\Mod"));
	CHECK(IsStoragePath(root, L"C:\\Games\\DELTARUNE\\mods\\data\\Mod\\sub dir\\x.y.z"));
	CHECK(!IsStoragePath(root, L"C:\\Games\\DELTARUNE\\mods\\config\\"));
	CHECK(!IsStoragePath(root, L"C:\\Games\\DELTARUNE\\mods\\config"));
	CHECK(!IsStoragePath(root, L"C:\\Games\\DELTARUNE\\mods\\data\\"));
	CHECK(!IsStoragePath(root, L"C:\\Games\\DELTARUNE\\mods\\aurie\\ModHost.dll"));
	CHECK(!IsStoragePath(root, L"C:\\Games\\DELTARUNE\\mods\\dataX\\Mod\\a.txt"));
	CHECK(!IsStoragePath(root, L"C:\\Games\\DELTARUNE\\mods\\modloader.ini"));
	CHECK(!IsStoragePath(root, L"C:\\Games\\DELTARUNE\\data.win"));
	CHECK(!IsStoragePath(root, L"D:\\Other\\mods\\data\\Mod\\a.txt"));
	CHECK(!IsStoragePath(root, L"C:\\Games\\DELTARUNE\\mods\\data\\..\\aurie\\x.dll"));   // not normalized
	CHECK(!IsStoragePath(root, L"C:\\Games\\DELTARUNE\\mods\\data\\Mod\\..\\..\\x"));
	CHECK(!IsStoragePath(root, L"C:\\Games\\DELTARUNE\\mods\\data\\Mod\\a.txt:stream"));
	CHECK(!IsStoragePath(root, L"C:\\Games\\DELTARUNE\\mods\\data\\Mod/a.txt"));
	CHECK(!IsStoragePath(root, L"C:\\Games\\DELTARUNE\\mods\\data\\Mod\\\\a.txt"));
	CHECK(!IsStoragePath(root, L"C:\\Games\\DELTARUNE\\mods\\data\\.hidden\\a.txt"));
	CHECK(!IsStoragePath(root, L"C:\\Games\\DELTARUNE\\mods\\data\\NUL\\a.txt"));
	CHECK(!IsStoragePath(root, L"C:\\Games\\DELTARUNE\\mods\\config\\con.ini"));
	CHECK(!IsStoragePath(L"", L"C:\\Games\\DELTARUNE\\mods\\data\\Mod\\a.txt"));

	if (g_Failures)
		std::printf("%d storage check(s) failed\n", g_Failures);
	else
		std::printf("storage tests passed\n");
	return g_Failures ? 1 : 0;
}
