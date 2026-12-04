#include <cstdio>

#include "../../src/native/zone_reload_policy.hpp"

static int failures;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

int main() {
    using zone_reload::staged_targets;

    // nothing staged
    CHECK(staged_targets({"mod.ff", "mod.sabl"}, zone_reload::mod_files()).empty());

    // the zone and one bank staged, in the order of the known list, case ignored; an unknown staged file is not a target
    auto s = staged_targets({"mod.sabs", "MOD.FF.NEXT", "mod.sabs.next", "evil.dll.next", "mod.ff"}, zone_reload::mod_files());
    CHECK(s.size() == 2 && s[0] == "mod.ff" && s[1] == "mod.sabs");
    CHECK(zone_reload::mod_reload_wanted(s));

    // banks without the zone: no reload
    auto banks = staged_targets({"mod.sabl.next"}, zone_reload::mod_files());
    CHECK(banks.size() == 1 && !zone_reload::mod_reload_wanted(banks));

    // a usermap: its level zone, the art zone of the client, the base list; another map's names are not targets
    auto u = staged_targets({"cp_iwz.ff.next", "cp_iwz_art.ff.next", "cp_iwz.base.next", "cp_other.ff.next", "cp_iwz.ff"}, zone_reload::usermap_files("cp_iwz"));
    CHECK(u.size() == 3 && u[0] == "cp_iwz.ff" && u[1] == "cp_iwz.base" && u[2] == "cp_iwz_art.ff");
    CHECK(zone_reload::art_reload_wanted(u, "cp_iwz"));
    CHECK(!zone_reload::art_reload_wanted({"cp_iwz.ff"}, "cp_iwz"));

    // a name that only starts like a target is not one
    CHECK(staged_targets({"mod.ff.next.next", "xmod.ff.next"}, zone_reload::mod_files()).empty());

    // shaders named by their content hash are the same bytes; a technique set or a material is not
    CHECK(zone_reload::content_named(15, "808af73e3b5284f4") && zone_reload::content_named(12, "DCF5DE8892E4203E"));
    CHECK(!zone_reload::content_named(17, "808af73e3b5284f4") && !zone_reload::content_named(15, "eq_effectunlit") && !zone_reload::content_named(15, "808af73e3b5284f"));

    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::printf("zone_reload_test: ok\n");
    return 0;
}
