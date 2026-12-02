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
        constexpr std::uintptr_t in_use_address = 0x143CA1600ull;
        constexpr std::size_t origin_offset = 0x14Cu;
        constexpr std::size_t max_entities = 2048u;

        const gsc::builtin_function stock_sortbydistance =
            reinterpret_cast<gsc::builtin_function>(stock_sortbydistance_addr);

        const game::dvar_t* fast_sort_dvar = nullptr;
        std::atomic<bool> hooked_sort{false};
        std::atomic<std::uint64_t> fast_calls{0};
        std::atomic<std::uint64_t> fallback_calls{0};

        bool in_use(const std::size_t slot) noexcept
        {
            return reinterpret_cast<const unsigned char*>(in_use_address)[slot] != 0;
        }

        void fast_sortbydistance_builtin()
        {
            if (!fast_sort_dvar || fast_sort_dvar->type != game::DVAR_TYPE_INT || fast_sort_dvar->current.integer == 0)
            {
                stock_sortbydistance();
                return;
            }

            if (game::scr_VmPub->outparamcount < 2)
            {
                stock_sortbydistance();
                return;
            }

            const auto& arg_arr = game::scr_VmPub->top[0];
            const auto& arg_org = game::scr_VmPub->top[-1];
            if (arg_arr.type != game::VAR_POINTER || arg_org.type != game::VAR_VECTOR || !arg_org.u.vectorValue)
            {
                fallback_calls.fetch_add(1, std::memory_order_relaxed);
                stock_sortbydistance();
                return;
            }

            const float ox = arg_org.u.vectorValue[0];
            const float oy = arg_org.u.vectorValue[1];
            const float oz = arg_org.u.vectorValue[2];
            if (!std::isfinite(ox) || !std::isfinite(oy) || !std::isfinite(oz))
            {
                fallback_calls.fetch_add(1, std::memory_order_relaxed);
                stock_sortbydistance();
                return;
            }

            const unsigned int arr_id = arg_arr.u.uintValue;
            const auto* arr_obj = script_var_layout::object<game::ObjectVariableValue>(arr_id);
            if (!arr_obj || (arr_obj->w.type & 0xFFu) != static_cast<std::uint32_t>(game::VAR_ARRAY))
            {
                fallback_calls.fetch_add(1, std::memory_order_relaxed);
                stock_sortbydistance();
                return;
            }

            const std::uint32_t expected_count = arr_obj->u.f.next;
            if (expected_count > max_entities)
            {
                fallback_calls.fetch_add(1, std::memory_order_relaxed);
                stock_sortbydistance();
                return;
            }

            const auto* children = script_var_layout::object_children<game::ObjectVariableChildren>(arr_id);
            if (!children)
            {
                fallback_calls.fetch_add(1, std::memory_order_relaxed);
                stock_sortbydistance();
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
                    stock_sortbydistance();
                    return;
                }

                // Require integer-indexed array element holding a live classnum==0 entity
                const std::uint32_t raw_key = static_cast<std::uint32_t>(static_cast<unsigned char>(slot->name_lo)) |
                    (static_cast<std::uint32_t>(slot->k.keys.name_hi) << 8);
                if (raw_key < 0x800000u || slot->type != static_cast<char>(game::VAR_POINTER) || n >= max_entities)
                {
                    fallback_calls.fetch_add(1, std::memory_order_relaxed);
                    stock_sortbydistance();
                    return;
                }

                const std::uint32_t ent_obj_id = slot->u.u.uintValue;
                const auto* ent_obj = script_var_layout::object<game::ObjectVariableValue>(ent_obj_id);
                if (!ent_obj || ent_obj->w.type != static_cast<std::uint32_t>(game::VAR_ENTITY))
                {
                    fallback_calls.fetch_add(1, std::memory_order_relaxed);
                    stock_sortbydistance();
                    return;
                }

                const std::uint16_t entnum = ent_obj->u.o.u.entnum;
                if (entnum >= max_entities || !in_use(entnum))
                {
                    fallback_calls.fetch_add(1, std::memory_order_relaxed);
                    stock_sortbydistance();
                    return;
                }

                const auto* ent_bytes = reinterpret_cast<const unsigned char*>(&game::g_entities[entnum]);
                float pos[3]{};
                std::memcpy(pos, ent_bytes + origin_offset, sizeof(pos));
                if (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2]))
                {
                    fallback_calls.fetch_add(1, std::memory_order_relaxed);
                    stock_sortbydistance();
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
                stock_sortbydistance();
                return;
            }

            if (!gsc_sort_accel::sort_entities_by_distance(
                    xs.data(), ys.data(), zs.data(), n, ox, oy, oz, sorted_order.data()))
            {
                fallback_calls.fetch_add(1, std::memory_order_relaxed);
                stock_sortbydistance();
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
                stock_sortbydistance();
                return;
            }
            fast_calls.fetch_add(1, std::memory_order_relaxed);
        }

        void install_sortbydistance_hook()
        {
            if (hooked_sort.load(std::memory_order_acquire)) return;
            for (std::size_t i = 0; i < gsc::func_table_count; ++i)
            {
                if (gsc::func_table[i] == stock_sortbydistance)
                {
                    gsc::func_table[i] = &fast_sortbydistance_builtin;
                    hooked_sort.store(true, std::memory_order_release);
                    console::info("[paris_gsc_accel] hooked GScr_sortbydistance at func_table[%zu] (AVX2 + O(N) radix)\n", i);
                    return;
                }
            }
        }
    }

    class component final : public component_interface
    {
    public:
        void post_unpack() override
        {
            if (!game::environment::is_dedi()) return;

            scheduler::once([]
            {
                fast_sort_dvar = game::Dvar_RegisterInt("paris_fast_sortbydistance", 1, 0, 1, game::DVAR_FLAG_NONE,
                    "Accelerate sortbydistance() on entity arrays via direct RAM origin reads, AVX2, and O(N) radix sort");
                install_sortbydistance_hook();

                command::add("paris_sort_bench", [](const command::params&)
                {
                    install_sortbydistance_hook();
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

            // Retry hook once server frames begin in case script function table populates after main::once
            scheduler::loop(install_sortbydistance_hook, scheduler::server, 1000ms);
        }
    };
}

REGISTER_COMPONENT(paris_gsc_accel::component)
