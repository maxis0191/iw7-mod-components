#include <std_include.hpp>
#include "loader/component_loader.hpp"
#include "game/game.hpp"
#include "console/console.hpp"
#include "zone_reload_policy.hpp"
#include "usermap_base_policy.hpp"
#include <utils/flags.hpp>
#include <utils/hook.hpp>
#include <utils/string.hpp>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <string>
#include <vector>

// Staged zone files (docs/ZONE-RELOAD.md): a mod or a usermap changed while the game runs, taken at the next level load without a new process.
//
// The engine's level load (0x1403B9C90: map name, flags) returns at once when the map's zone is still loaded: a `map` of the same map keeps every file it read
// (29 Nov 2026, a joined pair: the client loads only `<map>_load`, the server's zone table slot of the level is unchanged byte for byte). Otherwise it frees
// the level's zones (FUN_1405AE560: DB_UnloadFastfilesByZoneFlags(0x80)) and queues the new level's. This component:
//  1. at the entry of the level load, when a staged `<file>.next` exists for the mod (fs_game) or for this map's usermap folder and the level is loaded, frees
//     the level's zones itself (the call FUN_1405AE560 makes), so the engine does a real load;
//  2. right after the engine's level free (FUN_1405AE560, hooked), when no level holds a usermap's files or an asset of the mod, swaps every staged file in, and
//     - the mod (a global zone, DB_ZONE_GLOBAL_TIER1, loaded once at the start by fastfiles.cpp load_fastfiles1_stub and never freed by a level): frees the zone
//       `mod` ALONE and queues it again with the flags it had, before the level's zones are queued;
//     - a usermap's art zone (a global zone of the client): the same;
//     - the level's own files: nothing more, the load that follows reads them;
//  3. after the level load, when the mod was loaded again, walks the asset name table. At the start the engine links `mod` before global_mp, global_cp,
//     common_mp and common_cp (zone table of 29 Nov 2026: slot 30 against 31 to 50), and the zone linked first holds a name (docs/USERMAP-BASE.md). A mod asset
//     that now sits behind another zone's entry of the same name is not the asset a fresh process would run. The count is logged; a test tool takes the reload
//     as equal to a fresh process only when it is 0.
// The engine frees zones by flag mask only (FUN_140A7B7D0 frees every zone whose flags meet the mask; the zone match FUN_1403BBF40 compares names only for
// flags 0xF800), so a free of `mod` by mask 0x2 would free every global zone. The match is hooked: a request whose name pointer is one of this component's own
// names matches the zone of that name only. Every other request of the engine is matched as before.
// No staged file: nothing changes (two directory reads per level load).
namespace paris_zone_reload
{
	namespace
	{
		constexpr std::uintptr_t level_load_function = 0x1403B9C90ull;      // void (map name, flags): the level load of server and client
		constexpr std::uintptr_t level_free_function = 0x1405AE560ull;      // frees the level's zones (mask 0x80); one caller, the level load
		constexpr std::uintptr_t unload_by_flags_function = 0x140A7BCE0ull; // DB_UnloadFastfilesByZoneFlags (flags, sync)
		constexpr std::uintptr_t zone_match_function = 0x1403BBF40ull;      // bool (XZoneInfo* request, zone flags, zone name)
		constexpr std::uintptr_t zone_free_function = 0x140A7B7D0ull;       // void (XZoneInfo* requests, count, sync flags): the body of DB_UnloadFastfilesByZoneFlags
		constexpr std::uintptr_t asset_table = 0x1453E7370ull;              // s_assetManager_table: 20-byte entries (+0 header, +0xC the next entry of the same name, +0x12 zone slot)
		constexpr std::uint32_t asset_entries = 0x19C00u;
		constexpr int global_tier1 = 0x2;                                   // DB_ZONE_GLOBAL_TIER1: the flags of `mod` and of an art zone in the zone table
		constexpr int level_flag = 0x80;                                    // DB_ZONE_GAME: the level's zones

		utils::hook::detour level_load_hook;
		utils::hook::detour level_free_hook;
		utils::hook::detour zone_match_hook;
		utils::hook::detour weapon_by_index_hook;
		bool mod_reloaded = false;
		bool reloaded_once = false;                                         // a mod was loaded again in this process: the weapon list is traced
		constexpr std::uintptr_t weapon_by_index_function = 0x1405CFAA0ull; // WeaponDef* (index): the name of entry `index` of the NetConstStrings weapon list, looked up as a weapon
		constexpr std::uintptr_t ncs_weapon_name_function = 0x1406D4F50ull; // bool (index, const char** name)

		// names whose pointer marks a free by name (the engine may keep a zone name pointer: they live as long as the process)
		std::deque<std::string>& own_names()
		{
			static std::deque<std::string> names;
			return names;
		}

		const char* own_name(const std::string& name)
		{
			for (const auto& n : own_names())
			{
				if (n == name)
				{
					return n.data();
				}
			}

			own_names().push_back(name);
			return own_names().back().data();
		}

		bool is_own_name(const char* p)
		{
			for (const auto& n : own_names())
			{
				if (n.data() == p)
				{
					return true;
				}
			}

			return false;
		}

		bool zone_match_stub(game::XZoneInfo* request, unsigned int zone_flags, const char* zone_name)
		{
			if (request != nullptr && request->name != nullptr && is_own_name(request->name))
			{
				return (static_cast<unsigned int>(request->allocFlags) & zone_flags) != 0 && usermap_base::same_zone_name(request->name, zone_name);
			}

			return zone_match_hook.invoke<bool>(request, zone_flags, zone_name);
		}

		int zone_slot(const char* name)
		{
			for (int slot = 1; slot < usermap_base::zone_slots; ++slot)
			{
				if (game::DB_Zones_IsValidZoneIndex(slot) && usermap_base::same_zone_name(game::DB_Zones_GetZoneNameFromIndex(slot), name))
				{
					return slot;
				}
			}

			return 0;
		}

		bool zone_loaded(const char* name)
		{
			return zone_slot(name) != 0;
		}

		std::vector<std::string> names_in(const std::filesystem::path& folder)
		{
			std::vector<std::string> names;
			std::error_code ec;
			if (folder.empty() || !std::filesystem::is_directory(folder, ec))
			{
				return names;
			}

			for (const auto& entry : std::filesystem::directory_iterator(folder, ec))
			{
				names.push_back(entry.path().filename().string());
			}

			return names;
		}

		std::filesystem::path mod_folder()
		{
			const auto* base = game::Dvar_FindVar("fs_basepath");
			const auto* mod = game::Dvar_FindVar("fs_game");
			if (base == nullptr || mod == nullptr || base->current.string == nullptr || mod->current.string == nullptr || !*mod->current.string)
			{
				return {};
			}

			return std::filesystem::path(base->current.string) / mod->current.string;
		}

		std::vector<std::string> mod_staged()
		{
			return zone_reload::staged_targets(names_in(mod_folder()), zone_reload::mod_files());
		}

		std::vector<std::string> usermap_staged(const std::string& map)
		{
			if (!usermap_base::valid_zone_name(map))
			{
				return {};
			}

			return zone_reload::staged_targets(names_in(std::filesystem::path("usermaps") / map), zone_reload::usermap_files(map));
		}

		// Every staged target of one folder swapped in: " <file>=<bytes>" for each one moved, " <file>=FAILED(error n)" for each one that was not.
		int swap_in(const std::filesystem::path& folder, const std::vector<std::string>& targets, std::string& said)
		{
			int failed = 0;
			for (const auto& target : targets)
			{
				const auto to = (folder / target).string();
				const auto from = to + zone_reload::staged_suffix();
				if (MoveFileExA(from.data(), to.data(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
				{
					std::error_code ec;
					said += utils::string::va(" %s=%llu", target.data(), static_cast<unsigned long long>(std::filesystem::file_size(to, ec)));
				}
				else
				{
					++failed;
					said += utils::string::va(" %s=FAILED(error %lu)", target.data(), GetLastError());
				}
			}

			return failed;
		}

		// One global zone freed by name (its own name pointer marks the request for zone_match_stub).
		bool free_global(const char* zone)
		{
			if (!zone_loaded(zone))
			{
				return true;
			}

			game::XZoneInfo request{};
			request.name = own_name(zone);
			request.allocFlags = global_tier1;
			request.freeFlags = 0;
			utils::hook::invoke<void>(zone_free_function, &request, 1u, 0ull);
			return !zone_loaded(zone);
		}

		// queued with the flags of the start (fastfiles.cpp add_zone: the custom flag, so the engine adds none of its extra zones)
		void load_global(const char* zone)
		{
			game::XZoneInfo info{};
			info.name = own_name(zone);
			info.allocFlags = global_tier1 | game::DB_ZONE_CUSTOM;
			info.freeFlags = 0;
			game::DB_LoadXAssets(&info, 1, game::DBSyncMode::DB_LOAD_ASYNC);
		}

		void reload_mod()
		{
			const auto staged = mod_staged();
			if (staged.empty())
			{
				return;
			}

			const auto* mod = game::Dvar_FindVar("fs_game");
			const auto* name = mod != nullptr && mod->current.string != nullptr ? mod->current.string : "?";
			if (!zone_reload::mod_reload_wanted(staged))
			{
				console::warn("[paris zone reload] mod %s: staged sound banks without mod.ff.next are left alone\n", name);
				return;
			}

			const auto was_loaded = zone_loaded("mod");
			if (!free_global("mod"))
			{
				console::error("[paris zone reload] mod %s FAILED: the zone mod could not be freed; nothing swapped\n", name);
				return;
			}

			std::string said;
			const auto failed = swap_in(mod_folder(), staged, said);
			load_global("mod");
			mod_reloaded = true;
			reloaded_once = true;
			console::info("[paris zone reload] mod %s %s:%s; zone mod %s, queued again\n", name, failed ? "FAILED" : "swapped", said.data(), was_loaded ? "freed" : "was not loaded");
		}

		void reload_usermaps()
		{
			for (const auto& map : names_in("usermaps"))
			{
				const auto staged = usermap_staged(map);
				if (staged.empty())
				{
					continue;
				}

				const auto art = map + "_art";
				const auto art_loaded = zone_reload::art_reload_wanted(staged, map) && zone_loaded(art.data());
				if (art_loaded && !free_global(art.data()))
				{
					console::error("[paris zone reload] usermap %s FAILED: the zone %s could not be freed; nothing swapped\n", map.data(), art.data());
					continue;
				}

				std::string said;
				const auto failed = swap_in(std::filesystem::path("usermaps") / map, staged, said);
				if (art_loaded)
				{
					load_global(art.data());
				}

				console::info("[paris zone reload] usermap %s %s:%s%s\n", map.data(), failed ? "FAILED" : "swapped", said.data(), art_loaded ? "; art zone freed, queued again" : "");
			}
		}

		// The assets of one zone and how many of them sit behind another zone's entry of the same name (the entry a name answers with is the first of its chain).
		void link_order(const char* zone, int& total, int& behind)
		{
			total = behind = 0;
			const auto slot = zone_slot(zone);
			if (slot == 0)
			{
				return;
			}

			const auto* table = reinterpret_cast<const std::uint8_t*>(asset_table);
			std::vector<std::uint8_t> parked(asset_entries, 0);
			for (std::uint32_t i = 1; i < asset_entries; ++i)
			{
				const auto* e = table + static_cast<std::size_t>(i) * 20;
				const auto older = *reinterpret_cast<const std::uint32_t*>(e + 0xC);
				if (*reinterpret_cast<void* const*>(e) != nullptr && older != 0 && older < asset_entries)
				{
					parked[older] = 1;
				}
			}

			for (std::uint32_t i = 1; i < asset_entries; ++i)
			{
				const auto* e = table + static_cast<std::size_t>(i) * 20;
				if (*reinterpret_cast<void* const*>(e) != nullptr && *reinterpret_cast<const std::uint16_t*>(e + 0x12) == slot)
				{
					++total;
					behind += parked[i];
				}
			}
		}

		// Trace (only after a mod reload): an entry of the weapon list whose weapon is not found. The dedicated server's spawn builds its weapon table from this
		// list (FUN_140BC3B80, from SV_SpawnServer 0x140C56050 through FUN_140C58DD0) and, after a reload of the mod, the process ends there (exit -1, 29 Nov 2026).
		void* weapon_by_index_stub(std::uint32_t index)
		{
			auto* result = weapon_by_index_hook.invoke<void*>(index);
			if (reloaded_once)
			{
				const char* name = nullptr;
				const auto known = utils::hook::invoke<int>(ncs_weapon_name_function, index, &name);
				if (result == nullptr || *reinterpret_cast<void* const*>(reinterpret_cast<const std::uint8_t*>(result) + 8) == nullptr)
				{
					console::error("[paris zone reload] weapon list entry %u (%s) has no weapon%s\n", index, known && name ? name : "?", result ? " definition" : "");
				}
			}

			return result;
		}

		void level_load_stub(const char* map, std::uint8_t flags)
		{
			const auto staged = !mod_staged().empty() || (map != nullptr && !usermap_staged(map).empty());
			if (staged && map != nullptr && zone_loaded(map) && (game::DB_Zones_GetInUseFlags() & level_flag) != 0)
			{
				// the engine's early return (the map's zone still loaded) would keep the old files: the level is freed as for another map
				console::info("[paris zone reload] level %s freed for a fresh load: staged files wait\n", map);
				utils::hook::invoke<void>(unload_by_flags_function, level_flag, 0);
			}

			mod_reloaded = false;
			level_load_hook.invoke<void>(map, flags);
			if (mod_reloaded)
			{
				mod_reloaded = false;
				int total = 0, behind = 0;
				link_order("mod", total, behind);
				console::info("[paris zone reload] mod link order: %d of %d assets behind another zone's of the same name (a fresh process: 0)\n", behind, total);
			}
		}

		void level_free_stub()
		{
			level_free_hook.invoke<void>();
			reload_mod();
			reload_usermaps();
		}
	}

	class component final : public component_interface
	{
	public:
		void post_unpack() override
		{
			// a test laboratory's switch: the public servers never run it
			if (!utils::flags::has_flag("paris-isolated-lab"))
			{
				return;
			}

			weapon_by_index_hook.create(weapon_by_index_function, weapon_by_index_stub);
			level_load_hook.create(level_load_function, level_load_stub);
			level_free_hook.create(level_free_function, level_free_stub);
			zone_match_hook.create(zone_match_function, zone_match_stub);
			console::info("[paris zone reload] ready: staged <file>.next of the mod and the usermaps are taken at the next level load\n");
		}
	};
}

REGISTER_COMPONENT(paris_zone_reload::component)
