// Redirects.hpp - redirects.txt parsing and precedence. Portable C++ (no Windows or YYToolkit
// headers), so tests/redirects.cpp runs natively. Included by ModuleMain.cpp.
#pragma once
#include <cstring>
#include <string>
#include <vector>

namespace redirects
{
	// Text files saved by Windows editors often start with a UTF-8 byte-order mark.
	inline const char* SkipBom(const char* s) { return std::strncmp(s, "\xEF\xBB\xBF", 3) == 0 ? s + 3 : s; }

	inline std::string Trim(const std::string& s)
	{
		size_t a = s.find_first_not_of(" \t\r\n");
		if (a == std::string::npos) return {};
		return s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
	}

	// "target = substitute", '#' starts a comment. False for blank, comment-only and malformed lines.
	inline bool ParseLine(const char* line, std::string& target, std::string& substitute)
	{
		std::string s = SkipBom(line);
		s = s.substr(0, s.find('#'));
		size_t eq = s.find('=');
		if (eq == std::string::npos) return false;
		target = Trim(s.substr(0, eq));
		substitute = Trim(s.substr(eq + 1));
		return !target.empty() && !substitute.empty();
	}

	// The redirect that applies: list is in load order and the last usable match wins, so a mod
	// whose substitute is not in this data.win leaves the event to an earlier mod's redirect.
	// matches(r) and usable(r) take a T&; nullptr when nothing applies.
	template <class T, class Matches, class Usable>
	T* Pick(std::vector<T>& list, Matches matches, Usable usable)
	{
		for (size_t i = list.size(); i-- > 0;)
			if (matches(list[i]) && usable(list[i])) return &list[i];
		return nullptr;
	}
}
