#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

#include "../../src/native/spatial_grid.hpp"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

struct test_ent
{
    std::uint16_t id;
    std::uint16_t flags;
    float x, y, z, r;
};

static std::vector<std::uint16_t> brute_sphere(const std::vector<test_ent>& ents, float qx, float qy, float qz, float r, std::uint16_t mask, bool add_r)
{
    std::vector<std::uint16_t> out;
    for (const auto& e : ents)
    {
        if (mask && (e.flags & mask) == 0) continue;
        const float dx = e.x - qx;
        const float dy = e.y - qy;
        const float dz = e.z - qz;
        const float lim = add_r ? (r + e.r) : r;
        if (dx * dx + dy * dy + dz * dz <= lim * lim) out.push_back(e.id);
    }
    std::sort(out.begin(), out.end());
    return out;
}

static std::vector<std::uint16_t> brute_cone(const std::vector<test_ent>& ents, float qx, float qy, float qz,
    float dx_dir, float dy_dir, float dz_dir, float cos_half, float r, std::uint16_t mask)
{
    const float len = std::sqrt(dx_dir * dx_dir + dy_dir * dy_dir + dz_dir * dz_dir);
    const float nx = dx_dir / len, ny = dy_dir / len, nz = dz_dir / len;
    const float rhs_cos = cos_half >= 0.0f ? (cos_half * cos_half) : -(cos_half * cos_half);
    std::vector<std::uint16_t> out;
    for (const auto& e : ents)
    {
        if (mask && (e.flags & mask) == 0) continue;
        const float dx = e.x - qx, dy = e.y - qy, dz = e.z - qz;
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 > r * r) continue;
        if (d2 == 0.0f) { out.push_back(e.id); continue; }
        const float d = dx * nx + dy * ny + dz * nz;
        if (cos_half >= 0.0f && d < 0.0f) continue;
        const float lhs = d >= 0.0f ? (d * d) : -(d * d);
        if (lhs >= rhs_cos * d2) out.push_back(e.id);
    }
    std::sort(out.begin(), out.end());
    return out;
}

static std::uint16_t brute_nearest(const std::vector<test_ent>& ents, float qx, float qy, float qz, float max_r, std::uint16_t mask)
{
    float best = max_r * max_r;
    std::uint16_t best_id = 0xFFFFu;
    bool found = false;
    for (const auto& e : ents)
    {
        if (mask && (e.flags & mask) == 0) continue;
        const float dx = e.x - qx, dy = e.y - qy, dz = e.z - qz;
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 <= best && (!found || d2 < best || (d2 == best && e.id < best_id)))
        {
            found = true;
            best = d2;
            best_id = e.id;
        }
    }
    return best_id;
}

int main()
{
    spatial_grid::grid<2048, 1024> g;
    std::mt19937 rng(0xCAFEBABEu);
    std::uniform_real_distribution<float> pos_dist(-2500.0f, 2500.0f);
    std::uniform_real_distribution<float> z_dist(-200.0f, 400.0f);
    std::uniform_real_distribution<float> rad_dist(0.0f, 32.0f);
    std::uniform_real_distribution<float> query_r(50.0f, 1600.0f);

    // Empty grid checks
    std::uint16_t buf[2048]{};
    CHECK(g.query_sphere(0, 0, 0, 500.f, 0, buf, 2048) == 0);
    CHECK(g.query_nearest(0, 0, 0, 500.f, 0) == 0xFFFFu);

    // IEEE-754 addition grouping regression: (4096, 1, 1) within r=4096 must match scalar vs SIMD & exclude NaN/Inf
    spatial_grid::grid<32, 64> g_edge;
    g_edge.insert(7, 1, 4096.0f, 1.0f, 1.0f);
    CHECK(!g_edge.insert(8, 1, std::numeric_limits<float>::infinity(), 0.0f, 0.0f));
    CHECK(!g_edge.insert(9, 1, 2.0e6f, 0.0f, 0.0f));
    for (int k = 0; k < 8; ++k) g_edge.insert(static_cast<std::uint16_t>(20 + k), 1, 9000.0f, 0.0f, 0.0f);
    std::uint16_t s1[32]{}, s2[32]{};
    const auto n1 = g_edge.query_sphere(0.0f, 0.0f, 0.0f, 4096.0f, 1, s1, 32);
    const auto n2 = g_edge.query_sphere_simd(0.0f, 0.0f, 0.0f, 4096.0f, 1, s2, 32);
    CHECK(n1 == n2);
    CHECK(g_edge.query_cone(0, 0, 0, 1, 0, 0, 0.5f, std::numeric_limits<float>::quiet_NaN(), 1, s1, 32) == 0);

    // Cone behind-origin near-zero point (-5e-4, 0, 0) has d2=2.5e-7 <= 1e-6: must NOT match +X cone!
    spatial_grid::grid<16, 64> g_cone_edge;
    g_cone_edge.insert(1, 1, -5e-4f, 0.0f, 0.0f);
    g_cone_edge.insert(2, 1, 0.0f, 0.0f, 0.0f);
    std::uint16_t cone_hits[16]{};
    CHECK(g_cone_edge.query_cone(0, 0, 0, 1e30f, 0, 0, 0.5f, 100.0f, 1, cone_hits, 16) == 1);
    CHECK(cone_hits[0] == 2);

    // Radius above max_coord gets clamped cleanly to max_coord so hash search and SIMD agree
    spatial_grid::grid<16, 64> g_rad;
    g_rad.insert(5, 1, 1.0e6f, 0.0f, 0.0f, 5.0e6f);
    CHECK(g_rad.query_sphere(1000.0f, 0.0f, 0.0f, 100.0f, 1, cone_hits, 16, true) == 1);

    // Fuzz 200 frames x 5 queries = 1,000 exact equivalence checks on 320 clustered zombies
    for (int frame = 0; frame < 200; ++frame)
    {
        g.clear();
        std::vector<test_ent> ents;
        ents.reserve(320);
        for (int i = 0; i < 320; ++i)
        {
            test_ent e{
                static_cast<std::uint16_t>(18 + i),
                static_cast<std::uint16_t>((i % 5 == 0) ? 2 : 1),
                pos_dist(rng),
                pos_dist(rng),
                z_dist(rng),
                rad_dist(rng),
            };
            ents.push_back(e);
            CHECK(g.insert(e.id, e.flags, e.x, e.y, e.z, e.r));
        }

        for (int q = 0; q < 5; ++q)
        {
            const float qx = pos_dist(rng);
            const float qy = pos_dist(rng);
            const float qz = z_dist(rng);
            const float r = query_r(rng);
            const std::uint16_t mask = (q % 2 == 0) ? 1 : 0;
            const bool add_r = (q == 3);

            const auto n = g.query_sphere(qx, qy, qz, r, mask, buf, 2048, add_r);
            std::vector<std::uint16_t> got(buf, buf + n);
            std::sort(got.begin(), got.end());
            const auto exp = brute_sphere(ents, qx, qy, qz, r, mask, add_r);
            CHECK(got == exp);

            const auto n_cone = g.query_cone(qx, qy, qz, 1.0f, 0.5f, -0.25f, 0.707f, r, mask, buf, 2048);
            std::vector<std::uint16_t> got_cone(buf, buf + n_cone);
            std::sort(got_cone.begin(), got_cone.end());
            const auto exp_cone = brute_cone(ents, qx, qy, qz, 1.0f, 0.5f, -0.25f, 0.707f, r, mask);
            CHECK(got_cone == exp_cone);

            const auto nearest_got = g.query_nearest(qx, qy, qz, r, mask);
            const auto nearest_exp = brute_nearest(ents, qx, qy, qz, r, mask);
            CHECK(nearest_got == nearest_exp);
        }
    }

    // Epoch rollover test (clear 64 times quickly)
    for (int i = 0; i < 64; ++i)
    {
        g.clear();
        CHECK(g.size() == 0);
        CHECK(g.insert(1, 1, 10.f, 20.f, 0.f, 10.f));
        CHECK(g.query_sphere(10.f, 20.f, 0.f, 20.f, 1, buf, 16) == 1 && buf[0] == 1);
    }

    // Micro-benchmark: 320 entities all-pairs radius query (320 queries over 320 agents, 100 iterations)
    g.clear();
    std::vector<test_ent> bench_ents;
    for (int i = 0; i < 320; ++i)
    {
        test_ent e{static_cast<std::uint16_t>(18 + i), 1, pos_dist(rng), pos_dist(rng), 0.0f, 15.0f};
        bench_ents.push_back(e);
        g.insert(e.id, e.flags, e.x, e.y, e.z, e.r);
    }

    std::size_t sink = 0;
    const auto t0 = std::chrono::steady_clock::now();
    for (int iter = 0; iter < 100; ++iter)
    {
        for (const auto& e : bench_ents)
        {
            sink += g.query_sphere(e.x, e.y, e.z, 180.0f, 1, buf, 64, false);
        }
    }
    const auto t1 = std::chrono::steady_clock::now();
    for (int iter = 0; iter < 100; ++iter)
    {
        for (const auto& q : bench_ents)
        {
            std::size_t hits = 0;
            for (const auto& e : bench_ents)
            {
                const float dx = e.x - q.x, dy = e.y - q.y, dz = e.z - q.z;
                if (dx * dx + dy * dy + dz * dz <= 180.0f * 180.0f && hits < 64) ++hits;
            }
            sink += hits;
        }
    }
    const auto t2 = std::chrono::steady_clock::now();
    const double grid_us = std::chrono::duration<double, std::micro>(t1 - t0).count() / 100.0;
    const double brute_us = std::chrono::duration<double, std::micro>(t2 - t1).count() / 100.0;
    std::printf("spatial_grid_test: avx2=%d 320x320 grid=%.2f us/frame scalar_brute=%.2f us/frame speedup=%.2fx hits=%zu\n",
        spatial_grid::cpu_has_avx2() ? 1 : 0, grid_us, brute_us, brute_us / (grid_us > 0.01 ? grid_us : 0.01), sink);

    if (failures)
    {
        std::printf("spatial_grid_test: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("spatial_grid_test: ok\n");
    return 0;
}
