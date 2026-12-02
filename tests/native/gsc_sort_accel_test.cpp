#include "../../src/native/gsc_sort_accel.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <numeric>
#include <vector>

static std::vector<std::uint32_t> reference_sort(
    const float* xs, const float* ys, const float* zs, const std::size_t n,
    const float ox, const float oy, const float oz)
{
    std::vector<std::uint32_t> idx(n);
    std::iota(idx.begin(), idx.end(), 0u);
    auto d2 = [&](std::uint32_t i) -> float {
        const float dx = xs[i] - ox;
        const float dy = ys[i] - oy;
        const float dz = zs[i] - oz;
        return dx * dx + dy * dy + dz * dz;
    };
    std::stable_sort(idx.begin(), idx.end(), [&](std::uint32_t a, std::uint32_t b) {
        return d2(a) < d2(b);
    });
    return idx;
}

int main()
{
    constexpr std::size_t N = 320;
    alignas(32) std::array<float, N> xs{};
    alignas(32) std::array<float, N> ys{};
    alignas(32) std::array<float, N> zs{};

    std::uint32_t seed = 0x13579BDFu;
    auto rng = [&]() -> float {
        seed = seed * 1664525u + 1013904223u;
        return static_cast<float>(static_cast<std::int32_t>(seed) >> 12) * 0.01f;
    };

    for (std::size_t i = 0; i < N; ++i)
    {
        if (i % 17 == 0)
        {
            // Force exact distance ties to verify stable tie-breaking
            xs[i] = 100.0f;
            ys[i] = 200.0f;
            zs[i] = 10.0f;
        }
        else
        {
            xs[i] = rng();
            ys[i] = rng();
            zs[i] = rng();
        }
    }

    const float ox = 12.5f, oy = -45.25f, oz = 8.0f;
    std::array<std::uint32_t, N> got{};
    const bool ok = gsc_sort_accel::sort_entities_by_distance(xs.data(), ys.data(), zs.data(), N, ox, oy, oz, got.data());
    assert(ok);

    const auto expected = reference_sort(xs.data(), ys.data(), zs.data(), N, ox, oy, oz);
    for (std::size_t i = 0; i < N; ++i)
    {
        assert(got[i] == expected[i]);
    }

    // Small N (< 64) path + exact origin tie
    std::array<float, 19> sx{}, sy{}, sz{};
    sx.fill(ox); sy.fill(oy); sz.fill(oz);
    sx[5] = ox + 50.0f;
    sx[18] = ox - 1.0f;
    std::array<std::uint32_t, 19> sgot{};
    assert(gsc_sort_accel::sort_entities_by_distance(sx.data(), sy.data(), sz.data(), 19, ox, oy, oz, sgot.data()));
    const auto sexp = reference_sort(sx.data(), sy.data(), sz.data(), 19, ox, oy, oz);
    for (std::size_t i = 0; i < 19; ++i) assert(sgot[i] == sexp[i]);

    // Non-finite guard
    float bad_x[4] = {0.0f, std::numeric_limits<float>::quiet_NaN(), 2.0f, 3.0f};
    float bad_y[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    float bad_z[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    std::uint32_t bad_out[4]{};
    assert(!gsc_sort_accel::sort_entities_by_distance(bad_x, bad_y, bad_z, 4, 0.0f, 0.0f, 0.0f, bad_out));

    // IEEE-754 SIMD vs scalar tail rounding regression: 9 identical (4096, 1, 1) items must keep order 0..8
    std::array<float, 9> rx{}, ry{}, rz{};
    rx.fill(4096.0f);
    ry.fill(1.0f);
    rz.fill(1.0f);
    std::array<std::uint32_t, 9> rgot{};
    assert(gsc_sort_accel::sort_entities_by_distance(rx.data(), ry.data(), rz.data(), 9, 0.0f, 0.0f, 0.0f, rgot.data()));
    for (std::uint32_t i = 0; i < 9; ++i)
    {
        assert(rgot[i] == i);
    }

    // Benchmark 320-entity sort vs reference std::stable_sort
    constexpr int iters = 5000;
    volatile std::uint32_t sink = 0;
    const auto t0 = std::chrono::steady_clock::now();
    for (int it = 0; it < iters; ++it)
    {
        gsc_sort_accel::sort_entities_by_distance(xs.data(), ys.data(), zs.data(), N, ox, oy, oz, got.data());
        sink += got[it & 7];
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double accel_us = std::chrono::duration<double, std::micro>(t1 - t0).count() / iters;

    const auto t2 = std::chrono::steady_clock::now();
    for (int it = 0; it < iters; ++it)
    {
        auto r = reference_sort(xs.data(), ys.data(), zs.data(), N, ox, oy, oz);
        sink += r[it & 7];
    }
    const auto t3 = std::chrono::steady_clock::now();
    const double ref_us = std::chrono::duration<double, std::micro>(t3 - t2).count() / iters;

    std::printf("gsc_sort_accel_test: avx2=%d 320_sort=%.2f us ref_stable_sort=%.2f us speedup=%.2fx sink=%u ok\n",
        gsc_sort_accel::cpu_has_avx2() ? 1 : 0, accel_us, ref_us, ref_us / (accel_us > 0.001 ? accel_us : 0.001), sink);
    return 0;
}
