#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace nav_accel
{
    inline std::uint32_t float_bits(const float value) noexcept
    {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        return bits;
    }

    inline bool finite3(const float* v) noexcept
    {
        return v != nullptr && std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
    }

    inline bool row_equal(const float a[4], const float b[4]) noexcept
    {
        return std::memcmp(a, b, 16) == 0;
    }

    inline std::uint64_t make_stamp(const std::int32_t game_time, const std::uint32_t obstacle_epoch) noexcept
    {
        const std::uint32_t next_epoch = obstacle_epoch + 1u;
        const std::uint32_t epoch = next_epoch != 0u ? next_epoch : 1u;
        return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(game_time)) << 32) | static_cast<std::uint64_t>(epoch);
    }

    // Exact Boolean dominance short-circuit over the 4 probed trace outcomes of FUN_1403E5700:
    //   rows[0] -> (trace0 = 1, trace1 = 1)
    //   rows[1] -> (trace0 = 0, trace1 = 0)
    //   rows[2] -> (trace0 = 1, trace1 = 0)
    //   rows[3] -> (trace0 = 0, trace1 = 1)
    // Guarantees bit-for-bit identical output to evaluating real traces for all combinations while skipping
    // traces whose value cannot alter the selected row.
    template <typename TraceFn>
    inline void decide_plane_traces(const int traces, const float rows[4][4], TraceFn&& trace_fn, float out[4], unsigned* traces_evaluated = nullptr)
    {
        unsigned count = 0;
        if (traces <= 0)
        {
            std::memcpy(out, rows[0], 16);
            if (traces_evaluated) *traces_evaluated = 0;
            return;
        }

        if (traces == 1)
        {
            if (row_equal(rows[0], rows[1]))
            {
                std::memcpy(out, rows[0], 16);
            }
            else
            {
                ++count;
                const bool t0 = trace_fn(0);
                std::memcpy(out, t0 ? rows[0] : rows[1], 16);
            }
            if (traces_evaluated) *traces_evaluated = count;
            return;
        }

        const bool r0_eq_r2 = row_equal(rows[0], rows[2]); // t0 == 1 makes t1 irrelevant
        const bool r1_eq_r3 = row_equal(rows[1], rows[3]); // t0 == 0 makes t1 irrelevant
        const bool r0_eq_r3 = row_equal(rows[0], rows[3]); // t1 == 1 makes t0 irrelevant
        const bool r1_eq_r2 = row_equal(rows[1], rows[2]); // t1 == 0 makes t0 irrelevant

        const float* chosen = nullptr;
        if (r0_eq_r2 && r1_eq_r3 && row_equal(rows[0], rows[1]))
        {
            // All four result rows are bit-identical: no trace can alter the output.
            chosen = rows[0];
        }
        else if (r0_eq_r2 && r1_eq_r3)
        {
            // Output depends solely on t0.
            ++count;
            chosen = trace_fn(0) ? rows[0] : rows[1];
        }
        else if (r0_eq_r3 && r1_eq_r2)
        {
            // Output depends solely on t1.
            ++count;
            chosen = trace_fn(1) ? rows[0] : rows[1];
        }
        else if (r0_eq_r2)
        {
            // If t0 == 1, result is rows[0] regardless of t1.
            ++count;
            if (trace_fn(0))
            {
                chosen = rows[0];
            }
            else
            {
                ++count;
                chosen = trace_fn(1) ? rows[3] : rows[1];
            }
        }
        else if (r1_eq_r3)
        {
            // If t0 == 0, result is rows[1] regardless of t1.
            ++count;
            if (!trace_fn(0))
            {
                chosen = rows[1];
            }
            else
            {
                ++count;
                chosen = trace_fn(1) ? rows[0] : rows[2];
            }
        }
        else if (r0_eq_r3)
        {
            // If t1 == 1, result is rows[0] regardless of t0.
            ++count;
            if (trace_fn(1))
            {
                chosen = rows[0];
            }
            else
            {
                ++count;
                chosen = trace_fn(0) ? rows[2] : rows[1];
            }
        }
        else if (r1_eq_r2)
        {
            // If t1 == 0, result is rows[1] regardless of t0.
            ++count;
            if (!trace_fn(1))
            {
                chosen = rows[1];
            }
            else
            {
                ++count;
                chosen = trace_fn(0) ? rows[0] : rows[3];
            }
        }
        else
        {
            count = 2;
            const bool t0 = trace_fn(0);
            const bool t1 = trace_fn(1);
            if (t0)
            {
                chosen = t1 ? rows[0] : rows[2];
            }
            else
            {
                chosen = t1 ? rows[3] : rows[1];
            }
        }

        std::memcpy(out, chosen, 16);
        if (traces_evaluated) *traces_evaluated = count;
    }

    inline std::size_t mix64(std::uint64_t x) noexcept
    {
        x ^= x >> 33;
        x *= 0xff51afd7ed558ccduLL;
        x ^= x >> 33;
        x *= 0xc4ceb9fe1a85ec53uLL;
        x ^= x >> 33;
        return static_cast<std::size_t>(x);
    }

    template <std::size_t Slots = 64>
    class proj_cache
    {
        static_assert((Slots & (Slots - 1)) == 0, "Slots must be power of two");

        struct entry
        {
            std::uint64_t stamp = 0;
            std::uintptr_t nav = 0;
            std::uintptr_t extra = 0;
            std::uint64_t flags = 0;
            std::uint32_t x_bits = 0;
            std::uint32_t y_bits = 0;
            std::uint32_t z_bits = 0;
            std::uint8_t pass = 0;
            std::uint8_t point[16]{};
        };

        entry entries_[Slots]{};

        static std::size_t index_for(const std::uintptr_t nav, const std::uint64_t flags, const std::uintptr_t extra,
            const std::uint32_t xb, const std::uint32_t yb, const std::uint32_t zb) noexcept
        {
            std::uint64_t h = static_cast<std::uint64_t>(nav);
            h ^= static_cast<std::uint64_t>(extra) * 0x9e3779b97f4a7c15uLL;
            h = mix64(h ^ flags);
            h ^= (static_cast<std::uint64_t>(xb) << 32) | yb;
            h = mix64(h ^ static_cast<std::uint64_t>(zb));
            return h & (Slots - 1);
        }

    public:
        void clear() noexcept
        {
            for (auto& e : entries_) e.stamp = 0;
        }

        bool lookup(const std::uint64_t stamp, const void* nav, const std::uint64_t flags, const void* extra,
            const float* pt, bool& out_pass, unsigned char* out_point) const noexcept
        {
            if (stamp == 0 || !finite3(pt)) return false;
            const auto xb = float_bits(pt[0]);
            const auto yb = float_bits(pt[1]);
            const auto zb = float_bits(pt[2]);
            const auto nav_v = reinterpret_cast<std::uintptr_t>(nav);
            const auto extra_v = reinterpret_cast<std::uintptr_t>(extra);
            const auto& e = entries_[index_for(nav_v, flags, extra_v, xb, yb, zb)];
            if (e.stamp != stamp || e.nav != nav_v || e.extra != extra_v || e.flags != flags ||
                e.x_bits != xb || e.y_bits != yb || e.z_bits != zb)
            {
                return false;
            }
            out_pass = e.pass != 0;
            std::memcpy(out_point, e.point, 16);
            return true;
        }

        void store(const std::uint64_t stamp, const void* nav, const std::uint64_t flags, const void* extra,
            const float* pt, const bool pass, const unsigned char* out_point) noexcept
        {
            if (stamp == 0 || !finite3(pt)) return;
            const auto xb = float_bits(pt[0]);
            const auto yb = float_bits(pt[1]);
            const auto zb = float_bits(pt[2]);
            const auto nav_v = reinterpret_cast<std::uintptr_t>(nav);
            const auto extra_v = reinterpret_cast<std::uintptr_t>(extra);
            auto& e = entries_[index_for(nav_v, flags, extra_v, xb, yb, zb)];
            e.stamp = stamp;
            e.nav = nav_v;
            e.extra = extra_v;
            e.flags = flags;
            e.x_bits = xb;
            e.y_bits = yb;
            e.z_bits = zb;
            e.pass = pass ? 1u : 0u;
            std::memcpy(e.point, out_point, 16);
        }
    };

    template <std::size_t Slots = 8192>
    class ray_cache
    {
        static_assert((Slots & (Slots - 1)) == 0, "Slots must be power of two");

        struct entry
        {
            std::uint64_t stamp = 0;
            std::uintptr_t nav = 0;
            std::uintptr_t extra = 0;
            std::uint32_t flags = 0;
            std::uint32_t a_bits[3]{};
            std::uint32_t e_bits[3]{};
            std::uint8_t result = 0;
        };

        entry entries_[Slots]{};

        static std::size_t index_for(const std::uintptr_t nav, const std::uint32_t flags, const std::uintptr_t extra,
            const std::uint32_t a[3], const std::uint32_t e[3]) noexcept
        {
            std::uint64_t h = static_cast<std::uint64_t>(nav) ^ (static_cast<std::uint64_t>(extra) * 0x9e3779b97f4a7c15uLL);
            h ^= (static_cast<std::uint64_t>(flags) << 32) | a[0];
            h = mix64(h ^ ((static_cast<std::uint64_t>(a[1]) << 32) | a[2]));
            h = mix64(h ^ ((static_cast<std::uint64_t>(e[0]) << 32) | e[1]));
            h = mix64(h ^ static_cast<std::uint64_t>(e[2]));
            return h & (Slots - 1);
        }

    public:
        void clear() noexcept
        {
            for (auto& e : entries_) e.stamp = 0;
        }

        bool lookup(const std::uint64_t stamp, const void* nav, const std::uint32_t flags, const void* extra,
            const float* a, const float* e_pt, std::uint8_t& out_result) const noexcept
        {
            if (stamp == 0 || !finite3(a) || !finite3(e_pt)) return false;
            const std::uint32_t ab[3] = {float_bits(a[0]), float_bits(a[1]), float_bits(a[2])};
            const std::uint32_t eb[3] = {float_bits(e_pt[0]), float_bits(e_pt[1]), float_bits(e_pt[2])};
            const auto nav_v = reinterpret_cast<std::uintptr_t>(nav);
            const auto extra_v = reinterpret_cast<std::uintptr_t>(extra);
            const auto& slot = entries_[index_for(nav_v, flags, extra_v, ab, eb)];
            if (slot.stamp != stamp || slot.nav != nav_v || slot.extra != extra_v || slot.flags != flags ||
                std::memcmp(slot.a_bits, ab, 12) != 0 || std::memcmp(slot.e_bits, eb, 12) != 0)
            {
                return false;
            }
            out_result = slot.result;
            return true;
        }

        void store(const std::uint64_t stamp, const void* nav, const std::uint32_t flags, const void* extra,
            const float* a, const float* e_pt, const std::uint8_t result) noexcept
        {
            if (stamp == 0 || !finite3(a) || !finite3(e_pt)) return;
            const std::uint32_t ab[3] = {float_bits(a[0]), float_bits(a[1]), float_bits(a[2])};
            const std::uint32_t eb[3] = {float_bits(e_pt[0]), float_bits(e_pt[1]), float_bits(e_pt[2])};
            const auto nav_v = reinterpret_cast<std::uintptr_t>(nav);
            const auto extra_v = reinterpret_cast<std::uintptr_t>(extra);
            auto& slot = entries_[index_for(nav_v, flags, extra_v, ab, eb)];
            slot.stamp = stamp;
            slot.nav = nav_v;
            slot.extra = extra_v;
            slot.flags = flags;
            std::memcpy(slot.a_bits, ab, 12);
            std::memcpy(slot.e_bits, eb, 12);
            slot.result = result;
        }
    };
}
