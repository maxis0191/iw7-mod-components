#pragma once
#include <string>

// zlimit: how many ordinary zombies may be alive at once (docs/OWNER-CHEATS.md, "zlimit"). Game independent: tests/native/zlimit_test.cpp.
namespace paris_zlimit
{
	// A server that is not an agent-capacity build keeps the stock 24 records; otherwise 32 records stay reserved for specials, bosses and script models.
	constexpr int stock_records = 24;
	constexpr int reserve = 32;
	constexpr int max_digits = 4;

	inline int max_for(const int records)
	{
		return records - reserve > stock_records ? records - reserve : stock_records;
	}

	// The owner's owner-cheats check, set by owner_cheats.cpp when that component is built in (the default builds do not have it).
	inline bool (*owner_check)(int slot) = nullptr;

	// true when text is 1 to 4 decimal digits; value gets the number (0 means the maximum).
	inline bool parse(const std::string& text, int& value)
	{
		if (text.empty() || text.size() > max_digits) return false;
		int result = 0;
		for (const char c : text)
		{
			if (c < '0' || c > '9') return false;
			result = result * 10 + (c - '0');
		}
		value = result;
		return true;
	}

	struct result
	{
		int value;
		int max;
		bool clamped;
	};

	inline result resolve(const int requested, const int records)
	{
		const int max = max_for(records);
		if (requested <= 0) return { max, max, false };
		if (requested > max) return { max, max, true };
		return { requested, max, false };
	}
}
