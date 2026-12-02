#include <std_include.hpp>
#include "loader/component_loader.hpp"
#include "console/console.hpp"
#include "game/game.hpp"
#include "modpack_policy.hpp"
#include "paris_modpacks.hpp"

#include <utils/hook.hpp>
#include <utils/io.hpp>
#include <utils/string.hpp>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <unordered_set>
#include <utility>
#include <vector>

namespace paris_modpacks
{
    namespace
    {
        utils::hook::detour db_load_xassets_hook;

        std::string current_mod_root()
        {
            const auto* fs_basepath = game::Dvar_FindVar("fs_basepath");
            const auto* fs_game = game::Dvar_FindVar("fs_game");
            if (!fs_game || !fs_game->current.string || fs_game->current.string[0] == '\0')
            {
                return {};
            }
            const std::string base = (fs_basepath && fs_basepath->current.string) ? fs_basepath->current.string : ".";
            return utils::string::va("%s/%s", base.data(), fs_game->current.string);
        }

        void db_load_xassets_stub(game::XZoneInfo* zone_info, unsigned int zone_count, game::DBSyncMode sync_mode)
        {
            bool loads_mod = false;
            for (unsigned int i = 0; i < zone_count; ++i)
            {
                if (zone_info && zone_info[i].name && std::strcmp(zone_info[i].name, "mod") == 0)
                {
                    loads_mod = true;
                    break;
                }
            }

            if (!loads_mod)
            {
                db_load_xassets_hook.invoke<void>(zone_info, zone_count, sync_mode);
                return;
            }

            const auto mod_root = current_mod_root();
            if (mod_root.empty())
            {
                set_active_packs({});
                db_load_xassets_hook.invoke<void>(zone_info, zone_count, sync_mode);
                return;
            }

            std::string manifest_text;
            const auto manifest_path = mod_root + "/packs.json";
            std::error_code ec{};
            const auto fsz = std::filesystem::file_size(manifest_path, ec);
            if (ec || fsz > 65536u || !utils::io::read_file(manifest_path, &manifest_text))
            {
                set_active_packs({});
                db_load_xassets_hook.invoke<void>(zone_info, zone_count, sync_mode);
                return;
            }

            std::vector<std::string> rejected;
            const auto requested = modpack_policy::parse_manifest(manifest_text, &rejected);
            for (const auto& bad : rejected)
            {
                console::error("[paris_modpacks] rejected invalid pack name '%s' in %s\n", bad.c_str(), manifest_path.c_str());
            }

            std::vector<std::pair<std::string, std::string>> mounted;
            for (const auto& name : requested)
            {
                const auto rel = modpack_policy::pack_relative_path(name);
                const auto full = mod_root + "/" + rel;
                if (!utils::io::file_exists(full))
                {
                    console::warn("[paris_modpacks] pack '%s' missing at %s, skipped\n", name.c_str(), full.c_str());
                    continue;
                }
                mounted.emplace_back(name, full);
            }

            if (mounted.empty())
            {
                set_active_packs({});
                db_load_xassets_hook.invoke<void>(zone_info, zone_count, sync_mode);
                return;
            }

            constexpr std::size_t max_total_zones = 96u;
            std::unordered_set<std::string> existing;
            for (unsigned int i = 0; i < zone_count; ++i)
            {
                if (zone_info[i].name) existing.insert(modpack_policy::to_lower_ascii(zone_info[i].name));
            }

            std::vector<game::XZoneInfo> expanded;
            expanded.reserve(std::min<std::size_t>(max_total_zones, zone_count + mounted.size()));
            std::vector<std::pair<std::string, std::string>> active_mounted;
            bool packs_inserted = false;
            for (unsigned int i = 0; i < zone_count; ++i)
            {
                expanded.push_back(zone_info[i]);
                if (!packs_inserted && zone_info[i].name && std::strcmp(zone_info[i].name, "mod") == 0)
                {
                    packs_inserted = true;
                    const std::size_t remaining_orig = static_cast<std::size_t>(zone_count - 1u - i);
                    for (const auto& kv : mounted)
                    {
                        if (expanded.size() + remaining_orig >= max_total_zones) break;
                        const auto lower = modpack_policy::to_lower_ascii(kv.first);
                        if (!existing.insert(lower).second) continue;
                        expanded.push_back({intern_pack_zone_name(kv.first), game::DB_ZONE_GLOBAL_TIER1 | game::DB_ZONE_CUSTOM, 1});
                        active_mounted.push_back(kv);
                    }
                }
            }

            set_active_packs(active_mounted);
            console::info("[paris_modpacks] mounted %zu total zone(s) (%zu pack(s) alongside mod)\n", expanded.size(), active_mounted.size());
            db_load_xassets_hook.invoke<void>(expanded.data(), static_cast<unsigned int>(expanded.size()), sync_mode);
        }
    }

    class component final : public component_interface
    {
    public:
        void post_unpack() override
        {
            db_load_xassets_hook.create(0x140A78630, db_load_xassets_stub);
        }
    };
}

REGISTER_COMPONENT(paris_modpacks::component)
