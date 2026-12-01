#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace modpack_policy
{
    constexpr std::size_t max_packs = 64;
    constexpr std::size_t max_pack_name_len = 64;

    inline std::string to_lower_ascii(std::string_view s)
    {
        std::string out(s);
        for (auto& ch : out)
        {
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        return out;
    }

    inline bool is_reserved_zone(std::string_view name)
    {
        const auto lower = to_lower_ascii(name);
        static const char* const reserved[] = {
            "mod",
            "common",
            "common_mp",
            "common_cp",
            "code_post_gfx",
            "code_post_gfx_mp",
            "ui_mp",
            "iw7mod_global_mp",
            "iw7mod_ui_mp",
            "iw7mod_code_post_gfx",
            "cp_zmb",
            "cp_rave",
            "cp_disco",
            "cp_town",
            "cp_final",
            "cp_frontend",
        };
        for (const auto* r : reserved)
        {
            if (lower == r) return true;
        }
        return false;
    }

    inline bool valid_pack_name(std::string_view name)
    {
        if (name.empty() || name.size() > max_pack_name_len) return false;
        if (name.find("..") != std::string_view::npos) return false;
        for (const unsigned char ch : name)
        {
            const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
            if (!ok) return false;
        }
        return !is_reserved_zone(name);
    }

    inline std::string pack_relative_path(std::string_view pack_name)
    {
        if (!valid_pack_name(pack_name)) return {};
        return "packs/" + std::string(pack_name) + ".ff";
    }

    inline std::string pack_zone_from_filename(std::string_view base_filename)
    {
        if (base_filename.size() <= 3 || base_filename.substr(base_filename.size() - 3) != ".ff") return {};
        const auto stem = base_filename.substr(0, base_filename.size() - 3);
        if (!valid_pack_name(stem)) return {};
        return std::string(stem);
    }

    // Minimal, strict JSON manifest parser for `mods/<mod>/packs.json`:
    // Accepts `{"packs": ["pack_a", "pack_b"]}` (with optional extra top-level metadata fields).
    inline std::vector<std::string> parse_manifest(std::string_view json_text, std::vector<std::string>* rejected = nullptr)
    {
        std::vector<std::string> out;
        std::unordered_set<std::string> seen;

        auto skip_ws = [&](std::size_t& p)
        {
            while (p < json_text.size() && (json_text[p] == ' ' || json_text[p] == '\t' || json_text[p] == '\r' || json_text[p] == '\n'))
            {
                ++p;
            }
        };

        auto read_string = [&](std::size_t& p, std::string& val) -> bool
        {
            skip_ws(p);
            if (p >= json_text.size() || json_text[p] != '"') return false;
            ++p;
            val.clear();
            while (p < json_text.size())
            {
                const char c = json_text[p++];
                if (c == '"') return true;
                if (c == '\\')
                {
                    if (p >= json_text.size()) return false;
                    val.push_back(json_text[p++]);
                }
                else
                {
                    val.push_back(c);
                }
            }
            return false;
        };

        // Locate `"packs"` array inside top-level object
        std::size_t pos = 0;
        while (true)
        {
            const auto found = json_text.find("\"packs\"", pos);
            if (found == std::string_view::npos) return out;
            pos = found + 7;
            skip_ws(pos);
            if (pos < json_text.size() && json_text[pos] == ':')
            {
                ++pos;
                break;
            }
        }

        skip_ws(pos);
        if (pos >= json_text.size() || json_text[pos] != '[') return out;
        ++pos;

        while (pos < json_text.size())
        {
            skip_ws(pos);
            if (pos >= json_text.size()) break;
            if (json_text[pos] == ']') break;

            std::string entry;
            if (!read_string(pos, entry)) break;

            if (!valid_pack_name(entry))
            {
                if (rejected) rejected->push_back(entry);
            }
            else
            {
                const auto key = to_lower_ascii(entry);
                if (seen.find(key) == seen.end() && out.size() < max_packs)
                {
                    seen.insert(key);
                    out.push_back(entry);
                }
                else if (seen.find(key) == seen.end() && rejected)
                {
                    rejected->push_back(entry);
                }
            }

            skip_ws(pos);
            if (pos < json_text.size() && json_text[pos] == ',')
            {
                ++pos;
                continue;
            }
            if (pos < json_text.size() && json_text[pos] == ']') break;
            break;
        }

        return out;
    }
}
