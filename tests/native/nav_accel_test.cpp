#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <random>

#include "../../src/native/nav_accel.hpp"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

static void test_boolean_dominance()
{
    std::mt19937 rng(0x1337BEEFu);
    std::uniform_int_distribution<int> val_dist(0, 3);

    // Exhaustive fuzz over 2,000 random row equivalence patterns and all trace boolean outcomes.
    for (int trial = 0; trial < 2000; ++trial)
    {
        float rows[4][4]{};
        for (int k = 0; k < 4; ++k)
        {
            const int pattern = val_dist(rng);
            for (int c = 0; c < 4; ++c)
            {
                rows[k][c] = static_cast<float>(pattern * 10 + c) + 0.25f;
            }
        }

        for (int traces = 0; traces <= 2; ++traces)
        {
            for (int t0 = 0; t0 <= 1; ++t0)
            {
                for (int t1 = 0; t1 <= 1; ++t1)
                {
                    unsigned evals = 0;
                    float out[4]{};
                    nav_accel::decide_plane_traces(
                        traces,
                        rows,
                        [&](const int idx) -> bool { return idx == 0 ? (t0 != 0) : (t1 != 0); },
                        out,
                        &evals);

                    const float* expected = rows[0];
                    if (traces == 1)
                    {
                        expected = t0 ? rows[0] : rows[1];
                    }
                    else if (traces == 2)
                    {
                        if (t0 && t1) expected = rows[0];
                        else if (!t0 && !t1) expected = rows[1];
                        else if (t0 && !t1) expected = rows[2];
                        else expected = rows[3];
                    }
                    CHECK(std::memcmp(out, expected, 16) == 0);
                    CHECK(evals <= static_cast<unsigned>(traces));
                }
            }
        }
    }

    // Explicit check on dominance skipping: if rows[0] == rows[2] (t0==1 dominates), t1 is not evaluated when t0==1.
    float dom_rows[4][4]{
        {1.f, 2.f, 3.f, 4.f},
        {5.f, 6.f, 7.f, 8.f},
        {1.f, 2.f, 3.f, 4.f},
        {9.f, 10.f, 11.f, 12.f},
    };
    unsigned evals = 0;
    int calls[2]{};
    float out[4]{};
    nav_accel::decide_plane_traces(2, dom_rows, [&](int idx) { ++calls[idx]; return idx == 0; }, out, &evals);
    CHECK(evals == 1);
    CHECK(calls[0] == 1 && calls[1] == 0);
    CHECK(std::memcmp(out, dom_rows[0], 16) == 0);

    // Identical 4 rows must trigger 0 traces
    float same_rows[4][4]{
        {2.f, 3.f, 4.f, 5.f},
        {2.f, 3.f, 4.f, 5.f},
        {2.f, 3.f, 4.f, 5.f},
        {2.f, 3.f, 4.f, 5.f},
    };
    unsigned same_evals = 99;
    nav_accel::decide_plane_traces(2, same_rows, [&](int) { return false; }, out, &same_evals);
    CHECK(same_evals == 0);
}

static void test_caches_and_epochs()
{
    CHECK(nav_accel::make_stamp(0, 0) != 0);
    CHECK(nav_accel::make_stamp(1000, 0) != nav_accel::make_stamp(1000, 1));
    nav_accel::proj_cache<64> pc;
    nav_accel::ray_cache<64> rc;

    const void* nav = reinterpret_cast<const void*>(0x12340000ull);
    const void* extra = reinterpret_cast<const void*>(0x56780000ull);
    const float pt[3] = {128.5f, -256.25f, 32.0f};
    const float neg_zero_pt[3] = {-0.0f, -256.25f, 32.0f};
    const float pos_zero_pt[3] = {0.0f, -256.25f, 32.0f};
    const float nan_pt[3] = {std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f};

    unsigned char proj_out[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
    const auto stamp1 = nav_accel::make_stamp(1000, 1);
    const auto stamp2 = nav_accel::make_stamp(1050, 1);
    const auto stamp_obs = nav_accel::make_stamp(1000, 2);

    bool out_pass = false;
    unsigned char out_buf[16]{};
    CHECK(!pc.lookup(stamp1, nav, 7, extra, pt, out_pass, out_buf));

    pc.store(stamp1, nav, 7, extra, pt, true, proj_out);
    CHECK(pc.lookup(stamp1, nav, 7, extra, pt, out_pass, out_buf));
    CHECK(out_pass == true && std::memcmp(out_buf, proj_out, 16) == 0);

    // Different tick or obstacle epoch must miss immediately without memset.
    CHECK(!pc.lookup(stamp2, nav, 7, extra, pt, out_pass, out_buf));
    CHECK(!pc.lookup(stamp_obs, nav, 7, extra, pt, out_pass, out_buf));

    // -0.0f vs +0.0f distinction & NaN refusal
    pc.store(stamp1, nav, 7, extra, neg_zero_pt, false, proj_out);
    CHECK(pc.lookup(stamp1, nav, 7, extra, neg_zero_pt, out_pass, out_buf) && !out_pass);
    CHECK(!pc.lookup(stamp1, nav, 7, extra, pos_zero_pt, out_pass, out_buf));

    pc.store(stamp1, nav, 7, extra, nan_pt, true, proj_out);
    CHECK(!pc.lookup(stamp1, nav, 7, extra, nan_pt, out_pass, out_buf));

    // Raycast cache test
    const float a[3] = {10.0f, 20.0f, 30.0f};
    const float e[3] = {40.0f, 50.0f, 30.0f};
    std::uint8_t ray_res = 0;
    CHECK(!rc.lookup(stamp1, nav, 7, extra, a, e, ray_res));
    rc.store(stamp1, nav, 7, extra, a, e, 1);
    CHECK(rc.lookup(stamp1, nav, 7, extra, a, e, ray_res) && ray_res == 1);
    CHECK(!rc.lookup(stamp_obs, nav, 7, extra, a, e, ray_res));
}

int main()
{
    test_boolean_dominance();
    test_caches_and_epochs();
    if (failures)
    {
        std::printf("nav_accel_test: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("nav_accel_test: ok\n");
    return 0;
}
