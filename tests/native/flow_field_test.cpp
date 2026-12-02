#include "../../src/native/flow_field.hpp"

#include <array>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <queue>
#include <vector>

int main()
{
    static flow_field::field<128, 128> f;
    f.configure(-4096.0f, -4096.0f, 64.0f);
    f.clear_obstacles();

    // U-shaped wall trap between zombie (-600, 0) and player (600, 0):
    // vertical wall at x=0, y in [-700, 700], plus wings extending toward -x so greedy straight-line fails!
    f.stamp_world_box(-32.0f, -700.0f, 32.0f, 700.0f);
    f.stamp_world_box(-512.0f, 640.0f, 32.0f, 704.0f);
    f.stamp_world_box(-512.0f, -704.0f, 32.0f, -640.0f);

    const float txs[1] = {600.0f};
    const float tys[1] = {0.0f};
    const auto expanded = f.solve(txs, tys, 1);
    assert(expanded > 1000);

    // Sample zombie inside the U-pocket (-320, 0): greedy points +X (right into the wall!),
    // geodesic flow field must steer away from the wall (-X or +/-Y around the pocket!).
    float vx = 0.0f, vy = 0.0f, dist = 0.0f;
    assert(f.sample(-320.0f, 0.0f, vx, vy, dist));
    assert(vx <= 0.0f); // Must route around the mouth of the U-trap, not +X into the vertical barrier
    assert(dist > 1200.0f); // Geodesic path is strictly longer than Euclidean (920u)

    // Rollout 400 steps along flow field from inside U-pocket to confirm reaching the player cell!
    float zx = -320.0f, zy = 0.0f;
    bool reached = false;
    for (int step = 0; step < 400; ++step)
    {
        float svx = 0.0f, svy = 0.0f, sd = 0.0f;
        assert(f.sample(zx, zy, svx, svy, sd));
        if (sd <= 64.0f)
        {
            reached = true;
            break;
        }
        zx += svx * 32.0f;
        zy += svy * 32.0f;
    }
    assert(reached);

    // Regression (a): Duplicate targets in exact same cell must not hang solve() or erase obstacle
    flow_field::field<16, 16> f_dup;
    f_dup.configure(0.0f, 0.0f, 10.0f);
    f_dup.clear_obstacles();
    const float dup_x[2] = {55.0f, 56.0f};
    const float dup_y[2] = {55.0f, 56.0f};
    assert(f_dup.solve(dup_x, dup_y, 2) > 100);

    // Regression (b): Out-of-grid clamped target must NOT permanently clear border obstacle
    f_dup.clear_obstacles();
    f_dup.stamp_world_box(0.0f, 0.0f, 9.0f, 9.0f); // cell (0,0) blocked
    assert(f_dup.is_blocked_cell(0, 0));
    const float oob_x[1] = {-500.0f};
    const float oob_y[1] = {-500.0f};
    f_dup.solve(oob_x, oob_y, 1);
    assert(f_dup.is_blocked_cell(0, 0));

    // Regression (c): Multi-bucket Dial relink equivalence vs reference Dijkstra (triggers queued distance updates)
    {
        flow_field::field<16, 16> fd;
        fd.configure(0.0f, 0.0f, 10.0f);
        fd.clear_obstacles();
        fd.stamp_world_box(40.0f, 20.0f, 49.0f, 129.0f);
        fd.stamp_world_box(80.0f, 0.0f, 89.0f, 99.0f);
        const float ms_x[2] = {15.0f, 125.0f};
        const float ms_y[2] = {15.0f, 125.0f};
        const std::size_t got_exp = fd.solve(ms_x, ms_y, 2);

        // Reference Dijkstra on exact same 16x16 grid
        std::array<std::uint32_t, 256> ref_d{};
        ref_d.fill(0x3FFFFFFFu);
        using Node = std::pair<std::uint32_t, int>;
        std::priority_queue<Node, std::vector<Node>, std::greater<Node>> pq;
        for (int t = 0; t < 2; ++t)
        {
            const int idx = (t == 0) ? (1 * 16 + 1) : (12 * 16 + 12);
            ref_d[idx] = 0;
            pq.push({0u, idx});
        }
        static constexpr int ddx[8] = {1, -1, 0, 0, 1, 1, -1, -1};
        static constexpr int ddy[8] = {0, 0, 1, -1, 1, -1, 1, -1};
        std::size_t ref_exp = 0;
        while (!pq.empty())
        {
            auto [d, cur] = pq.top();
            pq.pop();
            if (d != ref_d[cur]) continue;
            ++ref_exp;
            const int cx = cur % 16, cy = cur / 16;
            for (int dir = 0; dir < 8; ++dir)
            {
                const int nx = cx + ddx[dir], ny = cy + ddy[dir];
                if (nx < 0 || ny < 0 || nx >= 16 || ny >= 16) continue;
                if (fd.is_blocked_cell(nx, ny)) continue;
                if (dir >= 4 && (fd.is_blocked_cell(nx, cy) || fd.is_blocked_cell(cx, ny))) continue;
                const std::uint32_t nd = d + (dir < 4 ? 10u : 14u);
                const int nidx = ny * 16 + nx;
                if (nd < ref_d[nidx])
                {
                    ref_d[nidx] = nd;
                    pq.push({nd, nidx});
                }
            }
        }
        assert(got_exp == ref_exp);
        for (int y = 0; y < 16; ++y)
        {
            for (int x = 0; x < 16; ++x)
            {
                float qvx = 0.0f, qvy = 0.0f, qd = 0.0f;
                const bool ok = fd.sample(x * 10.0f + 5.0f, y * 10.0f + 5.0f, qvx, qvy, qd);
                if (ref_d[y * 16 + x] < 0x3FFFFFFFu)
                {
                    assert(ok);
                    assert(std::fabs(qd - static_cast<float>(ref_d[y * 16 + x])) < 0.01f);
                }
                else
                {
                    assert(!ok);
                }
            }
        }
    }

    // Regression (d): sample() must minimize total cost (neighbor + step), not raw neighbor cost
    {
        flow_field::field<8, 8> fs;
        fs.configure(0.0f, 0.0f, 10.0f);
        fs.clear_obstacles();
        fs.stamp_world_box(40.0f, 50.0f, 49.0f, 79.0f); // block (4,5),(4,6),(4,7)
        const float tx[2] = {15.0f, 55.0f}; // (1,1) -> diag (3,3) cost 28; (5,7) -> card (5,4) cost 30
        const float ty[2] = {15.0f, 75.0f};
        fs.solve(tx, ty, 2);
        float svx = 0.0f, svy = 0.0f, sdist = 0.0f;
        assert(fs.sample(45.0f, 45.0f, svx, svy, sdist)); // cell (4,4)
        assert(std::fabs(sdist - 40.0f) < 0.01f);
        assert(svx > 0.9f && std::fabs(svy) < 0.1f); // Must pick cardinal +X (via=30+10=40) over diag (-X,-Y via=28+14=42)
    }

    // Regression (e): Non-finite and extreme 1e30f world coordinates must not cause UB or crashes
    {
        const float nan = std::numeric_limits<float>::quiet_NaN();
        f_dup.stamp_world_box(nan, 0.0f, 1e30f, -1e30f);
        f_dup.stamp_world_box(1e30f, 1e30f, 1e30f + 10.0f, 1e30f + 10.0f);
        assert(!f_dup.sample(nan, 0.0f, vx, vy, dist));
        assert(!f_dup.sample(1e30f, 1e30f, vx, vy, dist));
        assert(f_dup.world_to_cell_x(nan) < 0);
        assert(f_dup.world_to_cell_x(1e30f) >= 16);
    }

    // Benchmark 1x solve + 320 zombie samples
    constexpr int iters = 200;
    volatile float sink = 0.0f;
    const auto t0 = std::chrono::steady_clock::now();
    for (int it = 0; it < iters; ++it)
    {
        f.solve(txs, tys, 1);
        for (int a = 0; a < 320; ++a)
        {
            float qvx = 0.0f, qvy = 0.0f, qd = 0.0f;
            if (f.sample(-1000.0f + (a % 32) * 80.0f, -1000.0f + (a / 32) * 160.0f, qvx, qvy, qd))
            {
                sink += qvx + qvy;
            }
        }
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double us_per_frame = std::chrono::duration<double, std::micro>(t1 - t0).count() / iters;

    std::printf("flow_field_test: expanded=%zu solve+320_queries=%.2f us/frame sink=%.1f ok\n",
        expanded, us_per_frame, static_cast<double>(sink));
    return 0;
}
