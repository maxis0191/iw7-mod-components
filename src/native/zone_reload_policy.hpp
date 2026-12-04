#pragma once

#include <string>
#include <vector>

// Staged zone files (docs/ZONE-RELOAD.md): a test tool that changed a mod or a usermap writes the new file next to the old one as `<name>.next`; the game swaps
// it in at the one moment no level holds the old one (right after the level's zones were freed) and loads it again. Pure text rules, no engine calls, so they
// can be tested without the game (tests/native/zone_reload_test.cpp).
namespace zone_reload
{
	inline const char* staged_suffix()
	{
		return ".next";
	}

	// The files of a mod folder (fs_game): the zone and its two sound bank files. The zone itself must be staged for a reload: the banks are read by the zone.
	inline const std::vector<std::string>& mod_files()
	{
		static const std::vector<std::string> names = {"mod.ff", "mod.sabl", "mod.sabs"};
		return names;
	}

	// The files of a usermap folder that the game reads when the level loads (fastfiles.cpp find_usermap: the map's zone, its load zone, its streamed images and
	// sound banks; the arena and the reference build's base list), plus the client's art zone and the usermap's own patch zone.
	inline std::vector<std::string> usermap_files(const std::string& map)
	{
		return {map + ".ff", map + "_load.ff", map + ".pak", map + ".sabl", map + ".sabs", map + ".arena", map + ".base", map + "_art.ff", "patch_" + map + ".ff"};
	}

	inline bool ends_with(const std::string& text, const std::string& end)
	{
		return text.size() >= end.size() && text.compare(text.size() - end.size(), end.size(), end) == 0;
	}

	// ASCII case-insensitive equality (Windows file names).
	inline bool same_name(const std::string& a, const std::string& b)
	{
		if (a.size() != b.size())
		{
			return false;
		}

		for (std::size_t i = 0; i < a.size(); ++i)
		{
			auto x = a[i], y = b[i];
			x = (x >= 'A' && x <= 'Z') ? static_cast<char>(x - 'A' + 'a') : x;
			y = (y >= 'A' && y <= 'Z') ? static_cast<char>(y - 'A' + 'a') : y;
			if (x != y)
			{
				return false;
			}
		}

		return true;
	}

	// Of the names found in a folder, the known targets that have a staged file, in the order of `known`. Anything else staged is left alone (and reported by
	// the caller): the game never swaps a file it does not read.
	inline std::vector<std::string> staged_targets(const std::vector<std::string>& found, const std::vector<std::string>& known)
	{
		std::vector<std::string> out;
		for (const auto& target : known)
		{
			for (const auto& name : found)
			{
				if (same_name(name, target + staged_suffix()))
				{
					out.push_back(target);
					break;
				}
			}
		}

		return out;
	}

	// A mod reload happens only when its zone is staged.
	inline bool mod_reload_wanted(const std::vector<std::string>& staged)
	{
		for (const auto& name : staged)
		{
			if (same_name(name, "mod.ff"))
			{
				return true;
			}
		}

		return false;
	}

	// A usermap's art zone is a global zone of the client (loaded once at the start, fastfiles.cpp load_fastfiles1_stub): it needs the same free and load as the mod.
	inline bool art_reload_wanted(const std::vector<std::string>& staged, const std::string& map)
	{
		for (const auto& name : staged)
		{
			if (same_name(name, map + "_art.ff"))
			{
				return true;
			}
		}

		return false;
	}

	// A shader of the engine (compute, vertex, hull, domain, pixel shader, vertex declaration: types 11 to 16) is named by a 16-hex-digit hash of its content.
	// Two zones that hold the same such name hold the same bytes: which copy a material points at changes nothing, so it is no difference from a fresh process.
	inline bool content_named(int type, const std::string& name)
	{
		if (type < 11 || type > 16 || name.size() != 16)
		{
			return false;
		}

		for (const auto c : name)
		{
			if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
			{
				return false;
			}
		}

		return true;
	}
}
