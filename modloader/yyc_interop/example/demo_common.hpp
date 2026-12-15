// demo_common.hpp - checks shared by the script-hook example mods (PostHookDemo, ReplaceDemo,
// CombinedHooksDemo). Not part of the hook API; plugins only need script_hooks.hpp.
#pragma once
#include <script_hooks.hpp>
#include <algorithm>
#include <cstring>
#include <set>
#include <string>
#include <vector>

namespace demo
{
	// [demo] <key> from an ini file, as UTF-8 ("" when missing).
	inline std::string Option(const std::wstring& ini, const wchar_t* key, const wchar_t* fallback = L"")
	{
		wchar_t buf[512] = L"";
		GetPrivateProfileStringW(L"demo", key, fallback, buf, 512, ini.c_str());
		char out[1024] = "";
		WideCharToMultiByte(CP_UTF8, 0, buf, -1, out, sizeof(out), nullptr, nullptr);
		return out;
	}

	inline std::vector<std::string> Split(const std::string& s, char sep)
	{
		std::vector<std::string> out;
		size_t start = 0;
		while (start <= s.size())
		{
			size_t end = s.find(sep, start);
			if (end == std::string::npos) end = s.size();
			if (end > start) out.push_back(s.substr(start, end - start));
			start = end + 1;
		}
		return out;
	}

	// Pre/post pairing check: every pre-hook pushes (name, depth); every post-hook must find its
	// call on top. On VM, calls left open deeper than a new call or a return were discarded by
	// an exception unwind (pre-hook seen, no post-hook): those are counted as `unwound`, not as
	// errors.
	struct Pairing
	{
		struct Open { const char* name; int depth; };
		std::vector<Open> open;
		uint64_t calls = 0, returns = 0, mismatched = 0, unwound = 0;
		int maxDepth = 0;
		size_t maxOpen = 0;

		void Pre(const gm::CallInfo& call)
		{
			calls++;
			bool vm = gm::GetRunner() == gm::Runner::VM;
			while (vm && !open.empty() && open.back().depth >= call.depth)
			{
				open.pop_back();
				unwound++;
			}
			open.push_back({ call.name, call.depth });
			maxOpen = (std::max)(maxOpen, open.size());
			maxDepth = (std::max)(maxDepth, call.depth);
		}

		// False on a mismatch (the open call on top is left in place; see Top()).
		bool Post(const gm::ScriptCall& info)
		{
			returns++;
			bool vm = gm::GetRunner() == gm::Runner::VM;
			while (vm && !open.empty() && open.back().depth > info.depth)
			{
				open.pop_back();
				unwound++;
			}
			if (open.empty() || open.back().depth != info.depth || strcmp(open.back().name, info.name))
			{
				mismatched++;
				return false;
			}
			open.pop_back();
			return true;
		}

		const char* TopName() const { return open.empty() ? "-" : open.back().name; }
		int TopDepth() const { return open.empty() ? -1 : open.back().depth; }
	};

	// VM stack use seen at one call site: constant if calls leave no drift.
	struct StackTrack
	{
		int first = -1, last = -1, lo = 1 << 30, hi = -1;
		uint64_t samples = 0;
		std::set<int> distinct;

		void Add(void* vm)
		{
			if (!vm)
				return;
			int v = yyc::vm::StackInUse(vm);
			if (first < 0)
				first = v;
			last = v;
			lo = (std::min)(lo, v);
			hi = (std::max)(hi, v);
			samples++;
			if (distinct.size() < 64)
				distinct.insert(v);
		}

		bool Drifted() const { return samples && first != last; }

		std::string Describe(const char* what) const
		{
			char b[512];
			if (!samples)
				snprintf(b, sizeof(b), "%s: no bytecode calls sampled", what);
			else
				snprintf(b, sizeof(b), "%s: VM stack in use over %llu bytecode calls: first %d, last %d, min %d, max %d, "
					"%zu distinct -> %s", what, (unsigned long long)samples, first, last, lo, hi, distinct.size(),
					first == last ? "no drift" : "CHECK");
			return b;
		}
	};
}
