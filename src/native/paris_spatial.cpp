#include <std_include.hpp>
#include "loader/component_loader.hpp"
#include "command.hpp"
#include "console/console.hpp"
#include "flow_field.hpp"
#include "game/game.hpp"
#include "game/scripting/array.hpp"
#include "game/scripting/entity.hpp"
#include "game/scripting/vector.hpp"
#include "gsc/script_extension.hpp"
#include "scheduler.hpp"
#include "spatial_grid.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace paris_spatial
{
    namespace
    {
        constexpr std::size_t max_entities = 2048;
        constexpr std::uintptr_t in_use_address = 0x143CA1600;
        constexpr std::size_t origin_offset = 0x14C;
        constexpr std::size_t agent_offset = 0x190;
        constexpr std::size_t health_offset = 0x1E0;

        const game::dvar_t* enabled_dvar = nullptr;
        const game::dvar_t* builtins_dvar = nullptr;
        spatial_grid::grid<max_entities, 1024> server_grid;
        flow_field::field<128, 128> server_flow_field;
        std::atomic<std::uint64_t> last_build_us{0};
        std::atomic<std::size_t> last_count{0};

        template <typename T>
        T read_field(const void* base, const std::size_t offset)
        {
            T value{};
            std::memcpy(&value, static_cast<const unsigned char*>(base) + offset, sizeof(value));
            return value;
        }

        bool in_use(const std::size_t slot)
        {
            return reinterpret_cast<const unsigned char*>(in_use_address)[slot] != 0;
        }

        bool valid_live_slot(const std::size_t slot)
        {
            if (slot >= max_entities || !in_use(slot)) return false;
            const auto& ent = game::g_entities[slot];
            if (read_field<int>(&ent, health_offset) <= 0) return false;
            return ent.client != nullptr || read_field<std::uintptr_t>(&ent, agent_offset) != 0;
        }

        void rebuild_server_grid()
        {
            if (!enabled_dvar || enabled_dvar->type != game::DVAR_TYPE_INT || enabled_dvar->current.integer == 0 ||
                !game::SV_Loaded() || game::Com_GameMode_GetActiveGameMode() != game::GAME_MODE_CP)
            {
                server_grid.clear();
                last_count.store(0, std::memory_order_relaxed);
                return;
            }

            LARGE_INTEGER t0{}, t1{}, freq{};
            QueryPerformanceCounter(&t0);

            server_grid.clear();
            const std::size_t limit = static_cast<std::size_t>(std::min(2048, *game::svs_numclients > 0 ? 512 : 512));
            (void)limit;

            for (std::size_t slot = 0; slot < max_entities; ++slot)
            {
                if (!in_use(slot)) continue;
                const auto& ent = game::g_entities[slot];
                const auto health = read_field<int>(&ent, health_offset);
                if (health <= 0) continue;

                const bool is_player = ent.client != nullptr;
                const bool is_agent = !is_player && read_field<std::uintptr_t>(&ent, agent_offset) != 0;
                if (!is_player && !is_agent) continue;

                const auto pos = read_field<std::array<float, 3>>(&ent, origin_offset);
                const std::uint16_t flags = is_player ? 2u : 1u;
                server_grid.insert(static_cast<std::uint16_t>(slot), flags, pos[0], pos[1], pos[2], 15.0f);
            }

            QueryPerformanceCounter(&t1);
            QueryPerformanceFrequency(&freq);
            if (freq.QuadPart > 0 && t1.QuadPart >= t0.QuadPart)
            {
                const auto us = static_cast<std::uint64_t>(((t1.QuadPart - t0.QuadPart) * 1000000ll) / freq.QuadPart);
                last_build_us.store(us, std::memory_order_relaxed);
            }
            last_count.store(server_grid.size(), std::memory_order_relaxed);
        }
    }

    class component final : public component_interface
    {
    public:
        void post_unpack() override
        {
            if (!game::environment::is_dedi()) return;

            gsc::function::add("paris_spatial_sphere", [](const gsc::function_args& args) -> scripting::script_value
            {
                scripting::array out;
                if (!builtins_dvar || builtins_dvar->current.integer == 0 || args.size() < 2) return out;
                const auto org = args[0].as<scripting::vector>();
                const float radius = args[1].as<float>();
                const std::uint16_t mask = args.size() >= 3 ? static_cast<std::uint16_t>(args[2].as<int>()) : 1u;
                const std::size_t max_hits = args.size() >= 4
                    ? static_cast<std::size_t>(std::clamp(args[3].as<int>(), 1, 512))
                    : 64u;
                std::uint16_t hits[512]{};
                const std::size_t n = server_grid.query_sphere(
                    org.get_x(), org.get_y(), org.get_z(), radius, mask, hits, max_hits, true);
                for (std::size_t i = 0; i < n; ++i)
                {
                    if (!valid_live_slot(hits[i])) continue;
                    const unsigned int obj_id = game::Scr_GetEntityId(hits[i], 0);
                    if (obj_id) out.push(scripting::entity(obj_id));
                }
                return out;
            });

            gsc::function::add("paris_spatial_nearest", [](const gsc::function_args& args) -> scripting::script_value
            {
                if (!builtins_dvar || builtins_dvar->current.integer == 0 || args.size() < 2) return {};
                const auto org = args[0].as<scripting::vector>();
                const float radius = args[1].as<float>();
                const std::uint16_t mask = args.size() >= 3 ? static_cast<std::uint16_t>(args[2].as<int>()) : 1u;
                std::uint16_t exclude_entnum = 0xFFFFu;
                if (args.size() >= 4) exclude_entnum = static_cast<std::uint16_t>(args[3].as<int>());
                const std::uint16_t slot = server_grid.query_nearest(
                    org.get_x(), org.get_y(), org.get_z(), radius, mask, nullptr, exclude_entnum);
                if (slot != 0xFFFFu && valid_live_slot(slot))
                {
                    const unsigned int obj_id = game::Scr_GetEntityId(slot, 0);
                    if (obj_id) return scripting::entity(obj_id);
                }
                return {};
            });

            gsc::function::add("paris_spatial_cone", [](const gsc::function_args& args) -> scripting::script_value
            {
                scripting::array out;
                if (!builtins_dvar || builtins_dvar->current.integer == 0 || args.size() < 4) return out;
                const auto org = args[0].as<scripting::vector>();
                const auto fwd = args[1].as<scripting::vector>();
                const float cos_half = args[2].as<float>();
                const float radius = args[3].as<float>();
                const std::uint16_t mask = args.size() >= 5 ? static_cast<std::uint16_t>(args[4].as<int>()) : 1u;
                const std::size_t max_hits = args.size() >= 6
                    ? static_cast<std::size_t>(std::clamp(args[5].as<int>(), 1, 512))
                    : 64u;
                std::uint16_t hits[512]{};
                const std::size_t n = server_grid.query_cone(
                    org.get_x(), org.get_y(), org.get_z(),
                    fwd.get_x(), fwd.get_y(), fwd.get_z(),
                    cos_half, radius, mask, hits, max_hits);
                for (std::size_t i = 0; i < n; ++i)
                {
                    if (!valid_live_slot(hits[i])) continue;
                    const unsigned int obj_id = game::Scr_GetEntityId(hits[i], 0);
                    if (obj_id) out.push(scripting::entity(obj_id));
                }
                return out;
            });

            scheduler::once([]
            {
                enabled_dvar = game::Dvar_RegisterInt("paris_spatial_grid", 1, 0, 1, game::DVAR_FLAG_NONE,
                    "Maintain L1-resident AVX2 spatial hash grid on CP server frames");
                builtins_dvar = game::Dvar_RegisterInt("paris_spatial_builtins", 1, 0, 1, game::DVAR_FLAG_NONE,
                    "Enable native AVX2 spatial query GSC builtins (paris_spatial_sphere/nearest/cone)");
                scheduler::loop(rebuild_server_grid, scheduler::server);

                command::add("paris_spatial_bench", [](const command::params&)
                {
                    scheduler::once([]
                    {
                        std::uint16_t hits[256]{};
                        LARGE_INTEGER t0{}, t1{}, freq{};
                        QueryPerformanceCounter(&t0);
                        const auto n = server_grid.query_sphere(0.0f, 0.0f, 0.0f, 256.0f, 1, hits, 256, false);
                        QueryPerformanceCounter(&t1);
                        QueryPerformanceFrequency(&freq);
                        const double q_us = freq.QuadPart > 0
                            ? static_cast<double>(t1.QuadPart - t0.QuadPart) * 1e6 / static_cast<double>(freq.QuadPart)
                            : 0.0;

                        server_flow_field.configure(-4096.0f, -4096.0f, 64.0f);
                        server_flow_field.clear_obstacles();
                        const float pxs[1] = {0.0f};
                        const float pys[1] = {0.0f};
                        const auto f0 = std::chrono::steady_clock::now();
                        const auto expanded = server_flow_field.solve(pxs, pys, 1);
                        float fvx = 0.0f, fvy = 0.0f, fd = 0.0f;
                        server_flow_field.sample(512.0f, 512.0f, fvx, fvy, fd);
                        const auto f1 = std::chrono::steady_clock::now();
                        const double flow_us = std::chrono::duration<double, std::micro>(f1 - f0).count();

                        console::info("[paris_spatial] avx2=%d entities=%zu build_us=%llu query_256u_hits=%zu query_us=%.2f flow_cells=%zu flow_us=%.2f\n",
                            spatial_grid::cpu_has_avx2() ? 1 : 0,
                            last_count.load(std::memory_order_relaxed),
                            static_cast<unsigned long long>(last_build_us.load(std::memory_order_relaxed)),
                            n,
                            q_us,
                            expanded,
                            flow_us);
                    }, scheduler::server);
                });
            }, scheduler::main);
        }
    };
}

REGISTER_COMPONENT(paris_spatial::component)
