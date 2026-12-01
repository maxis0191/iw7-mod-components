#include <std_include.hpp>
#include "loader/component_loader.hpp"
#include "command.hpp"
#include "console/console.hpp"
#include "game/game.hpp"
#include "scheduler.hpp"
#include "spatial_grid.hpp"

#include <algorithm>
#include <array>
#include <atomic>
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
        spatial_grid::grid<max_entities, 1024> server_grid;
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

        void rebuild_server_grid()
        {
            if (!enabled_dvar || enabled_dvar->type != game::DVAR_TYPE_INT || enabled_dvar->current.integer == 0)
            {
                return;
            }
            if (!game::SV_Loaded() || game::Com_GameMode_GetActiveGameMode() != game::GAME_MODE_CP)
            {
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

            scheduler::once([]
            {
                enabled_dvar = game::Dvar_RegisterInt("paris_spatial_grid", 1, 0, 1, game::DVAR_FLAG_NONE,
                    "Maintain L1-resident AVX2 spatial hash grid on CP server frames");
                scheduler::loop(rebuild_server_grid, scheduler::server);

                command::add("paris_spatial_bench", [](const command::params&)
                {
                    std::uint16_t hits[256]{};
                    LARGE_INTEGER t0{}, t1{}, freq{};
                    QueryPerformanceCounter(&t0);
                    const auto n = server_grid.query_sphere(0.0f, 0.0f, 0.0f, 512.0f, 1, hits, 256, false);
                    QueryPerformanceCounter(&t1);
                    QueryPerformanceFrequency(&freq);
                    const double q_us = freq.QuadPart > 0
                        ? static_cast<double>(t1.QuadPart - t0.QuadPart) * 1e6 / static_cast<double>(freq.QuadPart)
                        : 0.0;
                    console::info("[paris_spatial] avx2=%d entities=%zu build_us=%llu query_512u_hits=%zu query_us=%.2f\n",
                        spatial_grid::cpu_has_avx2() ? 1 : 0,
                        last_count.load(std::memory_order_relaxed),
                        static_cast<unsigned long long>(last_build_us.load(std::memory_order_relaxed)),
                        n,
                        q_us);
                });
            }, scheduler::main);
        }
    };
}

REGISTER_COMPONENT(paris_spatial::component)
