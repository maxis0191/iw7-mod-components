#pragma once

#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "modpack_policy.hpp"

namespace paris_modpacks
{
    inline std::mutex& pack_mutex()
    {
        static std::mutex m;
        return m;
    }

    inline std::unordered_map<std::string, std::string>& active_pack_paths()
    {
        static std::unordered_map<std::string, std::string> map;
        return map;
    }

    // Persistent interned zone names so XZoneInfo::name pointers survive async DB_LoadXAssets
    inline const char* intern_pack_zone_name(const std::string& name)
    {
        static std::unordered_set<std::string> names;
        std::lock_guard<std::mutex> lock(pack_mutex());
        const auto [it, _] = names.insert(name);
        return it->c_str();
    }

    inline void merge_active_packs(const std::vector<std::pair<std::string, std::string>>& entries)
    {
        std::lock_guard<std::mutex> lock(pack_mutex());
        auto& map = active_pack_paths();
        for (const auto& kv : entries)
        {
            map[modpack_policy::to_lower_ascii(kv.first)] = kv.second;
        }
    }

    inline void set_active_packs(const std::vector<std::pair<std::string, std::string>>& entries)
    {
        {
            std::lock_guard<std::mutex> lock(pack_mutex());
            active_pack_paths().clear();
        }
        merge_active_packs(entries);
    }

    // Resolves `filename` (e.g. `bo3_weapons.ff`) against mounted packs of the active `fs_game` mod.
    // Returns empty string when `filename` is not a mounted modpack.
    inline std::string resolve_pack_file(const std::string& filename)
    {
        const auto stem = modpack_policy::pack_zone_from_filename(filename);
        if (stem.empty()) return {};
        std::lock_guard<std::mutex> lock(pack_mutex());
        const auto& map = active_pack_paths();
        const auto it = map.find(modpack_policy::to_lower_ascii(stem));
        if (it == map.end()) return {};
        return it->second;
    }
}
