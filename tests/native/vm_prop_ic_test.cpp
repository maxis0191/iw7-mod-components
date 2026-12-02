#include "../../src/native/vm_prop_ic.hpp"

#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>

int main()
{
    vm_prop_ic::cache<1024> ic;
    std::uint8_t state = 0;
    std::uint32_t desc = 0;

    // 1. Empty miss
    const auto tag0 = vm_prop_ic::cache<1024>::make_tag(12, 0, 0x001234u);
    assert(!ic.lookup(tag0, state, desc));

    // 2. Valid descriptor == 0 must hit with found state (distinguishable from missing)
    ic.store(tag0, static_cast<std::uint8_t>(vm_prop_ic::entry_state::found), 0u);
    assert(ic.lookup(tag0, state, desc));
    assert(state == static_cast<std::uint8_t>(vm_prop_ic::entry_state::found));
    assert(desc == 0u);

    // 3. Missing property (FindVariable == 0) must hit with missing state
    const auto tag_missing = vm_prop_ic::cache<1024>::make_tag(12, 0, 0x005678u);
    ic.store(tag_missing, static_cast<std::uint8_t>(vm_prop_ic::entry_state::missing), 0u);
    assert(ic.lookup(tag_missing, state, desc));
    assert(state == static_cast<std::uint8_t>(vm_prop_ic::entry_state::missing));

    // 4. class_map_obj_id change (e.g. Scr_Shutdown rebuild) invalidates via tag mismatch
    const auto tag_new_map = vm_prop_ic::cache<1024>::make_tag(13, 0, 0x001234u);
    assert(!ic.lookup(tag_new_map, state, desc));

    // 5. Same classnum / field_key across different classes stay distinct
    const auto tag_cls2 = vm_prop_ic::cache<1024>::make_tag(14, 2, 0x001234u);
    ic.store(tag_cls2, static_cast<std::uint8_t>(vm_prop_ic::entry_state::found), 0xBEEFu);
    assert(ic.lookup(tag_cls2, state, desc) && desc == 0xBEEFu);
    assert(ic.lookup(tag0, state, desc) && desc == 0u);

    // 6. Direct-mapped collision overwrite cleanly evicts prior entry without corruption
    vm_prop_ic::cache<64> small;
    const auto a = vm_prop_ic::cache<64>::make_tag(1, 0, 0x100u);
    const auto idx_a = vm_prop_ic::cache<64>::index_for(a);
    std::uint64_t b = 0;
    for (std::uint32_t k = 1; k < 512; ++k)
    {
        const auto cand = vm_prop_ic::cache<64>::make_tag(1, 0, 0x100u + k);
        if (vm_prop_ic::cache<64>::index_for(cand) == idx_a)
        {
            b = cand;
            break;
        }
    }
    assert(b != 0);
    small.store(a, static_cast<std::uint8_t>(vm_prop_ic::entry_state::found), 11u);
    small.store(b, static_cast<std::uint8_t>(vm_prop_ic::entry_state::found), 22u);
    assert(!small.lookup(a, state, desc));
    assert(small.lookup(b, state, desc) && desc == 22u);

    // 7. clear() wipes all entries
    ic.clear();
    assert(!ic.lookup(tag0, state, desc));
    assert(!ic.lookup(tag_missing, state, desc));
    assert(!ic.lookup(tag_cls2, state, desc));

    // 8. 100k hot lookup throughput benchmark
    for (std::uint32_t i = 0; i < 64; ++i)
    {
        ic.store(vm_prop_ic::cache<1024>::make_tag(12, 0, 0x1000u + i),
            static_cast<std::uint8_t>(vm_prop_ic::entry_state::found), i + 1u);
    }
    volatile std::uint64_t sink = 0;
    const auto t0 = std::chrono::steady_clock::now();
    for (std::uint32_t it = 0; it < 100000; ++it)
    {
        const auto t = vm_prop_ic::cache<1024>::make_tag(12, 0, 0x1000u + (it & 63u));
        std::uint8_t s = 0;
        std::uint32_t d = 0;
        if (ic.lookup(t, s, d)) sink += d;
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double ns = std::chrono::duration<double, std::nano>(t1 - t0).count() / 100000.0;
    std::printf("vm_prop_ic_test: 100k_lookups=%.2f ns/lookup sink=%llu ok\n",
        ns, static_cast<unsigned long long>(sink));
    return 0;
}
