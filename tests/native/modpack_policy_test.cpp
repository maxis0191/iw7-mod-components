#include <cstdio>
#include <string>
#include <vector>

#include "../../src/native/modpack_policy.hpp"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

int main()
{
    CHECK(modpack_policy::valid_pack_name("bo3_weapons"));
    CHECK(modpack_policy::valid_pack_name("zombies-variants-200"));
    CHECK(!modpack_policy::valid_pack_name(""));
    CHECK(!modpack_policy::valid_pack_name("../escape"));
    CHECK(!modpack_policy::valid_pack_name("packs/sub"));
    CHECK(!modpack_policy::valid_pack_name("packs\\sub"));
    CHECK(!modpack_policy::valid_pack_name("mod"));
    CHECK(!modpack_policy::valid_pack_name("cp_zmb"));
    CHECK(!modpack_policy::valid_pack_name("iw7mod_global_mp"));

    CHECK(modpack_policy::pack_relative_path("bo3_weapons") == "packs/bo3_weapons.ff");
    CHECK(modpack_policy::pack_relative_path("../bad").empty());
    CHECK(modpack_policy::pack_zone_from_filename("bo3_weapons.ff") == "bo3_weapons");
    CHECK(modpack_policy::pack_zone_from_filename("mod.ff").empty());
    CHECK(modpack_policy::pack_zone_from_filename("readme.txt").empty());

    const char* manifest = R"({
        "schema": 1,
        "packs": [
            "bo3_weapons",
            "zombies_variants_200",
            "../evil",
            "cp_zmb",
            "BO3_Weapons",
            "kino_textures_hd"
        ]
    })";
    std::vector<std::string> rejected;
    const auto packs = modpack_policy::parse_manifest(manifest, &rejected);
    CHECK(packs.size() == 3);
    CHECK(packs[0] == "bo3_weapons");
    CHECK(packs[1] == "zombies_variants_200");
    CHECK(packs[2] == "kino_textures_hd");
    CHECK(rejected.size() == 2);
    CHECK(rejected[0] == "../evil");
    CHECK(rejected[1] == "cp_zmb");

    // Empty / missing / nested / malformed / escaped / unclosed / trailing-comma packs array
    CHECK(modpack_policy::parse_manifest("{}").empty());
    CHECK(modpack_policy::parse_manifest("{\"packs\": []}").empty());
    CHECK(modpack_policy::parse_manifest("{\"nested\": {\"packs\": [\"bo3_weapons\"]}}").empty());
    CHECK(modpack_policy::parse_manifest("{\"packs\": [\"bo3_weapons\", ").empty());
    CHECK(modpack_policy::parse_manifest("{\"packs\": [\"bo3_weapons\",]}").empty());
    CHECK(modpack_policy::parse_manifest("{\"packs\": [\"bo3_weapons\"]").empty());
    CHECK(modpack_policy::parse_manifest("{\"packs\": [\"\\u0061\"]}").empty());
    CHECK(modpack_policy::parse_manifest("{\"packs\": [\"bo3_weapons\"], \"schema\": 2}").size() == 1);

    if (failures)
    {
        std::printf("modpack_policy_test: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("modpack_policy_test: ok\n");
    return 0;
}
