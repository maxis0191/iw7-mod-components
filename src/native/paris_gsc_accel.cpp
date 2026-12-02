#include <std_include.hpp>
#include "loader/component_loader.hpp"
#include "command.hpp"
#include "console/console.hpp"
#include "game/game.hpp"
#include "game/scripting/array.hpp"
#include "game/scripting/execution.hpp"
#include "game/scripting/script_value.hpp"
#include "gsc/script_extension.hpp"
#include "gsc_sort_accel.hpp"
#include "script_var_layout.hpp"
#include "scheduler.hpp"
#include "scripting.hpp"
#include "vm_prop_ic.hpp"
#include <utils/hook.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace paris_gsc_accel
{
    namespace
    {
        constexpr std::uintptr_t stock_sortbydistance_addr = 0x140B4C1C0ull;
        constexpr std::uintptr_t stock_prop_get_addr = 0x140C087C0ull;
        constexpr std::uintptr_t find_variable_addr = 0x140C05100ull;
        constexpr std::uintptr_t get_entity_field_value_addr = 0x140C09CC0ull;
        constexpr std::uintptr_t remove_ref_to_obj_addr = 0x140C05CA0ull;
        constexpr std::uintptr_t alloc_variable_addr = 0x140C04650ull;
        constexpr std::uintptr_t copy_array_addr = 0x140C04D80ull;
        constexpr std::uintptr_t in_use_address = 0x143CA1600ull;
        constexpr std::size_t origin_offset = 0x14Cu;
        constexpr std::size_t max_entities = 2048u;

        utils::hook::detour sortbydistance_hook;
        utils::hook::detour prop_get_hook;

        const game::dvar_t* fast_sort_dvar = nullptr;
        const game::dvar_t* prop_ic_dvar = nullptr;
        std::atomic<bool> hooked_sort{false};
        std::atomic<bool> hooked_prop_ic{false};
        std::atomic<std::uint64_t> fast_calls{0};
        std::atomic<std::uint64_t> fallback_calls{0};
        std::atomic<std::uint64_t> g_ic_gen{1};
        std::atomic<std::uint64_t> ic_hits{0};
        std::atomic<std::uint64_t> ic_misses{0};
        std::atomic<std::uint64_t> ic_missing_hits{0};
        std::atomic<std::uint64_t> ic_fallbacks{0};

        inline void relaxed_inc(std::atomic<std::uint64_t>& counter) noexcept
        {
            counter.store(counter.load(std::memory_order_relaxed) + 1u, std::memory_order_relaxed);
        }

        void* fast_prop_get_stub(void* out_val, const std::uint32_t obj_id, const std::uint32_t raw_key)
        {
            if (!out_val || !prop_ic_dvar || prop_ic_dvar->type != game::DVAR_TYPE_INT || prop_ic_dvar->current.integer == 0)
            {
                return prop_get_hook.invoke<void*>(out_val, obj_id, raw_key);
            }

            const auto* ent_obj = script_var_layout::object<game::ObjectVariableValue>(obj_id);
            if (!ent_obj)
            {
                relaxed_inc(ic_fallbacks);
                return prop_get_hook.invoke<void*>(out_val, obj_id, raw_key);
            }
            const std::uint32_t classnum = ent_obj->w.type >> 8;
            if (classnum >= 64u)
            {
                relaxed_inc(ic_fallbacks);
                return prop_get_hook.invoke<void*>(out_val, obj_id, raw_key);
            }

            const std::uint16_t class_map_obj_id = *reinterpret_cast<const std::uint16_t*>(
                0x141BBA600ull + static_cast<std::uint64_t>(classnum) * 16ull);
            if (class_map_obj_id == 0u)
            {
                relaxed_inc(ic_fallbacks);
                return prop_get_hook.invoke<void*>(out_val, obj_id, raw_key);
            }

            thread_local vm_prop_ic::cache<1024> tl_prop_ic;
            thread_local std::uint64_t tl_gen = 0;
            const std::uint64_t cur_gen = g_ic_gen.load(std::memory_order_acquire);
            if (tl_gen != cur_gen)
            {
                tl_prop_ic.clear();
                tl_gen = cur_gen;
            }

            const std::uint32_t field_key = (raw_key - 0x800000u) & 0xFFFFFFu;
            const std::uint64_t tag = vm_prop_ic::cache<1024>::make_tag(
                class_map_obj_id, static_cast<std::uint16_t>(classnum), field_key);

            std::uint8_t state = 0;
            std::uint32_t desc = 0;
            if (tl_prop_ic.lookup(tag, state, desc))
            {
                relaxed_inc(ic_hits);
            }
            else
            {
                relaxed_inc(ic_misses);
                using find_var_fn = std::uint16_t (*)(std::uint32_t, std::uint32_t);
                const std::uint16_t var_idx = reinterpret_cast<find_var_fn>(find_variable_addr)(class_map_obj_id, field_key);
                if (var_idx == 0u)
                {
                    state = static_cast<std::uint8_t>(vm_prop_ic::entry_state::missing);
                    desc = 0u;
                }
                else
                {
                    const auto* slot = script_var_layout::child<game::ChildVariableValue>(class_map_obj_id, var_idx);
                    if (!slot)
                    {
                        relaxed_inc(ic_fallbacks);
                        return prop_get_hook.invoke<void*>(out_val, obj_id, raw_key);
                    }
                    state = static_cast<std::uint8_t>(vm_prop_ic::entry_state::found);
                    desc = slot->u.u.uintValue;
                }
                tl_prop_ic.store(tag, state, desc);
            }

            auto* out_u32 = reinterpret_cast<std::uint32_t*>(out_val);
            if (state == static_cast<std::uint8_t>(vm_prop_ic::entry_state::missing))
            {
                relaxed_inc(ic_missing_hits);
                out_u32[2] = 0u;
                return out_val;
            }

            const std::uint16_t entnum = ent_obj->u.o.u.entnum;
            alignas(16) unsigned char tmp[16]{};
            using get_field_fn = const void* (*)(void*, std::uint32_t, std::uint32_t, std::uint32_t);
            const void* src = reinterpret_cast<get_field_fn>(get_entity_field_value_addr)(tmp, classnum, entnum, desc);
            std::memcpy(out_val, src, 16);

            // Preserve stock VAR_POINTER -> copy-on-write VAR_ARRAY (0x16) promotion at 0x140C08843..0x140C0888B
            if (out_u32[2] == 1u)
            {
                const std::uint32_t child_id = out_u32[0];
                const auto* child_bytes = script_var_layout::object<const unsigned char>(child_id);
                if (child_bytes && child_bytes[4] == 0x16u &&
                    *reinterpret_cast<const std::uint16_t*>(child_bytes) != 0u)
                {
                    reinterpret_cast<void (*)(std::uint32_t)>(remove_ref_to_obj_addr)(child_id);
                    std::uint32_t new_id = 0u;
                    auto* new_obj = reinterpret_cast<std::uint32_t* (*)(std::uint32_t*)>(alloc_variable_addr)(&new_id);
                    new_obj[0] = 0u;
                    new_obj[1] = 0x16u;
                    out_u32[0] = new_id;
                    reinterpret_cast<void (*)(std::uint32_t, std::uint32_t)>(copy_array_addr)(child_id, new_id);
                }
            }
            return out_val;
        }

        bool in_use(const std::size_t slot) noexcept
        {
            return reinterpret_cast<const unsigned char*>(in_use_address)[slot] != 0;
        }

        void fast_sortbydistance_builtin()
        {
            if (!fast_sort_dvar || fast_sort_dvar->type != game::DVAR_TYPE_INT || fast_sort_dvar->current.integer == 0)
            {
                sortbydistance_hook.invoke<void>();
                return;
            }

            if (game::scr_VmPub->outparamcount < 2)
            {
                sortbydistance_hook.invoke<void>();
                return;
            }

            const auto& arg_arr = game::scr_VmPub->top[0];
            const auto& arg_org = game::scr_VmPub->top[-1];
            if (arg_arr.type != game::VAR_POINTER || arg_org.type != game::VAR_VECTOR || !arg_org.u.vectorValue)
            {
                fallback_calls.fetch_add(1, std::memory_order_relaxed);
                sortbydistance_hook.invoke<void>();
                return;
            }

            const float ox = arg_org.u.vectorValue[0];
            const float oy = arg_org.u.vectorValue[1];
            const float oz = arg_org.u.vectorValue[2];
            if (!std::isfinite(ox) || !std::isfinite(oy) || !std::isfinite(oz))
            {
                fallback_calls.fetch_add(1, std::memory_order_relaxed);
                sortbydistance_hook.invoke<void>();
                return;
            }

            const unsigned int arr_id = arg_arr.u.uintValue;
            const auto* arr_obj = script_var_layout::object<game::ObjectVariableValue>(arr_id);
            if (!arr_obj || (arr_obj->w.type & 0xFFu) != static_cast<std::uint32_t>(game::VAR_ARRAY))
            {
                fallback_calls.fetch_add(1, std::memory_order_relaxed);
                sortbydistance_hook.invoke<void>();
                return;
            }

            const std::uint32_t expected_count = arr_obj->u.f.next;
            if (expected_count > max_entities)
            {
                fallback_calls.fetch_add(1, std::memory_order_relaxed);
                sortbydistance_hook.invoke<void>();
                return;
            }

            const auto* children = script_var_layout::object_children<game::ObjectVariableChildren>(arr_id);
            if (!children)
            {
                fallback_calls.fetch_add(1, std::memory_order_relaxed);
                sortbydistance_hook.invoke<void>();
                return;
            }

            // Thread-local zero-alloc buffers (single server VM thread owns execution)
            alignas(32) thread_local std::array<float, max_entities> xs{};
            alignas(32) thread_local std::array<float, max_entities> ys{};
            alignas(32) thread_local std::array<float, max_entities> zs{};
            thread_local std::array<std::uint32_t, max_entities> obj_ids{};
            thread_local std::array<std::uint32_t, max_entities> sorted_order{};

            std::size_t n = 0;
            auto cur = children->firstChild;
            while (cur)
            {
                const auto* slot = script_var_layout::child<game::ChildVariableValue>(arr_id, cur);
                if (!slot)
                {
                    fallback_calls.fetch_add(1, std::memory_order_relaxed);
                    sortbydistance_hook.invoke<void>();
                    return;
                }

                // Require integer-indexed array element holding a live classnum==0 entity
                const std::uint32_t raw_key = static_cast<std::uint32_t>(static_cast<unsigned char>(slot->name_lo)) |
                    (static_cast<std::uint32_t>(slot->k.keys.name_hi) << 8);
                if (raw_key < 0x800000u || slot->type != static_cast<char>(game::VAR_POINTER) || n >= max_entities)
                {
                    fallback_calls.fetch_add(1, std::memory_order_relaxed);
                    sortbydistance_hook.invoke<void>();
                    return;
                }

                const std::uint32_t ent_obj_id = slot->u.u.uintValue;
                const auto* ent_obj = script_var_layout::object<game::ObjectVariableValue>(ent_obj_id);
                if (!ent_obj || ent_obj->w.type != static_cast<std::uint32_t>(game::VAR_ENTITY))
                {
                    fallback_calls.fetch_add(1, std::memory_order_relaxed);
                    sortbydistance_hook.invoke<void>();
                    return;
                }

                const std::uint16_t entnum = ent_obj->u.o.u.entnum;
                if (entnum >= max_entities || !in_use(entnum))
                {
                    fallback_calls.fetch_add(1, std::memory_order_relaxed);
                    sortbydistance_hook.invoke<void>();
                    return;
                }

                const auto* ent_bytes = reinterpret_cast<const unsigned char*>(&game::g_entities[entnum]);
                float pos[3]{};
                std::memcpy(pos, ent_bytes + origin_offset, sizeof(pos));
                if (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2]))
                {
                    fallback_calls.fetch_add(1, std::memory_order_relaxed);
                    sortbydistance_hook.invoke<void>();
                    return;
                }

                obj_ids[n] = ent_obj_id;
                xs[n] = pos[0];
                ys[n] = pos[1];
                zs[n] = pos[2];
                ++n;
                cur = slot->nextSibling;
            }

            if (n != expected_count)
            {
                fallback_calls.fetch_add(1, std::memory_order_relaxed);
                sortbydistance_hook.invoke<void>();
                return;
            }

            if (!gsc_sort_accel::sort_entities_by_distance(
                    xs.data(), ys.data(), zs.data(), n, ox, oy, oz, sorted_order.data()))
            {
                fallback_calls.fetch_add(1, std::memory_order_relaxed);
                sortbydistance_hook.invoke<void>();
                return;
            }

            // Stack is validated and sorted; build result array BEFORE clearing incoming params so any failure can fall back cleanly.
            bool ok = true;
            {
                scripting::array result;
                const unsigned int out_id = result.get_entity_id();
                for (std::size_t i = 0; i < n; ++i)
                {
                    const std::uint32_t elem_obj_id = obj_ids[sorted_order[i]];
                    const unsigned int vid = game::GetNewArrayVariable(out_id, static_cast<unsigned int>(i));
                    auto* dst = script_var_layout::child<game::ChildVariableValue>(out_id, vid);
                    if (!dst)
                    {
                        ok = false;
                        break;
                    }
                    game::AddRefToValue(game::VAR_POINTER, {static_cast<int>(elem_obj_id)});
                    if (dst->type != static_cast<char>(game::VAR_UNDEFINED))
                    {
                        game::RemoveRefToValue(dst->type, dst->u.u);
                    }
                    dst->type = static_cast<char>(game::VAR_POINTER);
                    dst->u.u.pointerValue = elem_obj_id;
                }
                if (ok)
                {
                    game::Scr_ClearOutParams();
                    scripting::push_value(result);
                }
            }

            if (!ok)
            {
                fallback_calls.fetch_add(1, std::memory_order_relaxed);
                sortbydistance_hook.invoke<void>();
                return;
            }
            fast_calls.fetch_add(1, std::memory_order_relaxed);
        }
    }

    class component final : public component_interface
    {
    public:
        void post_unpack() override
        {
            if (!game::environment::is_dedi()) return;

            sortbydistance_hook.create(stock_sortbydistance_addr, &fast_sortbydistance_builtin);
            hooked_sort.store(true, std::memory_order_release);
            console::info("[paris_gsc_accel] detoured GScr_sortbydistance at 0x%llX (AVX2 + O(N) radix)\n",
                static_cast<unsigned long long>(stock_sortbydistance_addr));

            scripting::on_shutdown([](const bool free_scripts, const bool)
            {
                if (free_scripts)
                {
                    g_ic_gen.fetch_add(1u, std::memory_order_release);
                }
            });

            scheduler::once([]
            {
                prop_get_hook.create(stock_prop_get_addr, &fast_prop_get_stub);
                hooked_prop_ic.store(true, std::memory_order_release);
                console::info("[paris_gsc_accel] detoured VM class-property getter at 0x%llX (1024-slot L1 inline cache, script_var_layout)\n",
                    static_cast<unsigned long long>(stock_prop_get_addr));

                fast_sort_dvar = game::Dvar_RegisterInt("paris_fast_sortbydistance", 1, 0, 1, game::DVAR_FLAG_NONE,
                    "Accelerate sortbydistance() on entity arrays via direct RAM origin reads, AVX2, and O(N) radix sort");
                prop_ic_dvar = game::Dvar_RegisterInt("paris_vm_prop_ic", 1, 0, 1, game::DVAR_FLAG_NONE,
                    "Enable 1024-slot L1 inline cache for GSC class property lookups (0x140C087C0)");

                command::add("paris_ic_stats", [](const command::params&)
                {
                    const auto hits = ic_hits.load(std::memory_order_relaxed);
                    const auto misses = ic_misses.load(std::memory_order_relaxed);
                    const auto total = hits + misses;
                    const double hit_pct = total > 0 ? (100.0 * static_cast<double>(hits) / static_cast<double>(total)) : 0.0;
                    console::info("[paris_ic_stats] hooked=%d hits=%llu misses=%llu hit_rate=%.2f%% missing_hits=%llu fallbacks=%llu\n",
                        hooked_prop_ic.load(std::memory_order_relaxed) ? 1 : 0,
                        static_cast<unsigned long long>(hits),
                        static_cast<unsigned long long>(misses),
                        hit_pct,
                        static_cast<unsigned long long>(ic_missing_hits.load(std::memory_order_relaxed)),
                        static_cast<unsigned long long>(ic_fallbacks.load(std::memory_order_relaxed)));
                });

                command::add("paris_sort_bench", [](const command::params&)
                {
                    constexpr std::size_t N = 320;
                    alignas(32) std::array<float, N> xs{}, ys{}, zs{};
                    std::uint32_t seed = 0x2468ACE1u;
                    for (std::size_t i = 0; i < N; ++i)
                    {
                        seed = seed * 1664525u + 1013904223u;
                        xs[i] = static_cast<float>(static_cast<std::int32_t>(seed) >> 14);
                        seed = seed * 1664525u + 1013904223u;
                        ys[i] = static_cast<float>(static_cast<std::int32_t>(seed) >> 14);
                        zs[i] = 16.0f;
                    }
                    std::array<std::uint32_t, N> out{};
                    volatile std::uint32_t sink = 0;
                    const auto t0 = std::chrono::steady_clock::now();
                    for (int it = 0; it < 2000; ++it)
                    {
                        gsc_sort_accel::sort_entities_by_distance(xs.data(), ys.data(), zs.data(), N, 0.0f, 0.0f, 0.0f, out.data());
                        sink += out[it & 7];
                    }
                    const auto t1 = std::chrono::steady_clock::now();
                    const double us = std::chrono::duration<double, std::micro>(t1 - t0).count() / 2000.0;
                    console::info("[paris_sort_bench] hooked=%d avx2=%d sort320_us=%.2f fast_calls=%llu fallback_calls=%llu sink=%u\n",
                        hooked_sort.load(std::memory_order_relaxed) ? 1 : 0,
                        gsc_sort_accel::cpu_has_avx2() ? 1 : 0,
                        us,
                        static_cast<unsigned long long>(fast_calls.load(std::memory_order_relaxed)),
                        static_cast<unsigned long long>(fallback_calls.load(std::memory_order_relaxed)),
                        sink);
                });
            }, scheduler::main);
        }
    };
}

REGISTER_COMPONENT(paris_gsc_accel::component)
