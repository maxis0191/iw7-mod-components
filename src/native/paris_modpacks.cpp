#include <std_include.hpp>
#include "loader/component_loader.hpp"
#include "console/console.hpp"
#include "game/game.hpp"
#include "modpack_policy.hpp"
#include "paris_modpacks.hpp"

#include <utils/hook.hpp>
#include <utils/io.hpp>
#include <utils/string.hpp>

#include <cstring>
#include <string>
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
            if (!utils::io::read_file(manifest_path, &manifest_text))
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

            set_active_packs(mounted);
            if (mounted.empty())
            {
                db_load_xassets_hook.invoke<void>(zone_info, zone_count, sync_mode);
                return;
            }

            std::vector<game::XZoneInfo> expanded;
            expanded.reserve(zone_count + mounted.size());
            for (unsigned int i = 0; i < zone_count; ++i)
            {
                expanded.push_back(zone_info[i]);
                if (zone_info[i].name && std::strcmp(zone_info[i].name, "mod") == 0)
                {
                    for (const auto& kv : mounted)
                    {
                        expanded.push_back({kv.first.c_str(), game::DB_ZONE_GLOBAL_TIER1 | game::DB_ZONE_CUSTOM, 1});
                    }
                }
            }

            console::info("[paris_modpacks] mounted %zu modular pack(s) alongside mod\n", mounted.size());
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
