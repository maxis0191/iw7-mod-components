#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <immintrin.h>

#if defined(_MSC_VER)
#include <intrin.h>
#endif

namespace gsc_sort_accel
{
    inline bool cpu_has_avx2() noexcept
    {
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
        int info[4]{};
        __cpuid(info, 0);
        if (info[0] < 7) return false;
        __cpuidex(info, 1, 0);
        const bool osxsave = (info[2] & (1 << 27)) != 0;
        const bool avx = (info[2] & (1 << 28)) != 0;
        if (!osxsave || !avx) return false;
        const unsigned long long xcr0 = _xgetbv(0);
        if ((xcr0 & 0x6ull) != 0x6ull) return false;
        __cpuidex(info, 7, 0);
        return (info[1] & (1 << 5)) != 0;
#else
        return false;
#endif
    }

    inline bool pack_sort_key(const float dist_sq, const std::uint32_t idx, std::uint64_t& out_key) noexcept
    {
        if (!std::isfinite(dist_sq)) return false;
        // dist_sq >= 0: normalize -0.0f to +0.0f so all finite non-negative IEEE-754 floats preserve numeric order as uint32
        const float clean = (dist_sq <= 0.0f) ? 0.0f : dist_sq;
        std::uint32_t bits = 0;
        std::memcpy(&bits, &clean, sizeof(bits));
        out_key = (static_cast<std::uint64_t>(bits) << 32) | static_cast<std::uint64_t>(idx);
        return true;
    }

    inline bool compute_dist_sq_scalar(
        const float* xs, const float* ys, const float* zs, const std::size_t n,
        const float ox, const float oy, const float oz, std::uint64_t* keys) noexcept
    {
        if (!std::isfinite(ox) || !std::isfinite(oy) || !std::isfinite(oz)) return false;
        for (std::size_t i = 0; i < n; ++i)
        {
            const float dx = xs[i] - ox;
            const float dy = ys[i] - oy;
            const float dz = zs[i] - oz;
            const float d2 = dx * dx + dy * dy + dz * dz;
            if (!pack_sort_key(d2, static_cast<std::uint32_t>(i), keys[i])) return false;
        }
        return true;
    }

    inline bool compute_dist_sq_avx2(
        const float* xs, const float* ys, const float* zs, const std::size_t n,
        const float ox, const float oy, const float oz, std::uint64_t* keys) noexcept
    {
        if (!std::isfinite(ox) || !std::isfinite(oy) || !std::isfinite(oz)) return false;
        if (!cpu_has_avx2() || n < 8)
        {
            return compute_dist_sq_scalar(xs, ys, zs, n, ox, oy, oz, keys);
        }

        const __m256 vox = _mm256_set1_ps(ox);
        const __m256 voy = _mm256_set1_ps(oy);
        const __m256 voz = _mm256_set1_ps(oz);

        alignas(32) float buf[8]{};
        std::size_t i = 0;
        for (; i + 8 <= n; i += 8)
        {
            const __m256 dx = _mm256_sub_ps(_mm256_loadu_ps(xs + i), vox);
            const __m256 dy = _mm256_sub_ps(_mm256_loadu_ps(ys + i), voy);
            const __m256 dz = _mm256_sub_ps(_mm256_loadu_ps(zs + i), voz);
            // Match scalar left-to-right (dx*dx + dy*dy) + dz*dz rounding without requiring FMA CPUID
            const __m256 d2 = _mm256_add_ps(
                _mm256_add_ps(_mm256_mul_ps(dx, dx), _mm256_mul_ps(dy, dy)),
                _mm256_mul_ps(dz, dz));
            _mm256_store_ps(buf, d2);
            for (std::size_t lane = 0; lane < 8; ++lane)
            {
                if (!pack_sort_key(buf[lane], static_cast<std::uint32_t>(i + lane), keys[i + lane]))
                {
                    return false;
                }
            }
        }
        for (; i < n; ++i)
        {
            const float dx = xs[i] - ox;
            const float dy = ys[i] - oy;
            const float dz = zs[i] - oz;
            if (!pack_sort_key(dx * dx + dy * dy + dz * dz, static_cast<std::uint32_t>(i), keys[i]))
            {
                return false;
            }
        }
        return true;
    }

    // Zero-allocation O(N) stable sort by non-negative distance bits (keys initialized with idx in low 32 bits).
    inline void radix_sort_keys(std::uint64_t* keys, std::uint64_t* scratch, const std::size_t n) noexcept
    {
        if (n <= 1) return;
        if (n < 64)
        {
            std::sort(keys, keys + n);
            return;
        }

        std::uint64_t* src = keys;
        std::uint64_t* dst = scratch;

        for (unsigned pass = 0; pass < 4; ++pass)
        {
            const unsigned shift = 32u + pass * 8u;
            std::array<std::uint32_t, 256> counts{};
            for (std::size_t i = 0; i < n; ++i)
            {
                ++counts[(src[i] >> shift) & 0xFFu];
            }

            // Skip pass if all keys share the same byte value
            const std::uint32_t first_bucket = counts[(src[0] >> shift) & 0xFFu];
            if (first_bucket == static_cast<std::uint32_t>(n))
            {
                continue;
            }

            std::uint32_t sum = 0;
            for (std::size_t b = 0; b < 256; ++b)
            {
                const std::uint32_t c = counts[b];
                counts[b] = sum;
                sum += c;
            }

            for (std::size_t i = 0; i < n; ++i)
            {
                const auto k = src[i];
                const std::uint32_t bucket = static_cast<std::uint32_t>((k >> shift) & 0xFFu);
                dst[counts[bucket]++] = k;
            }
            std::swap(src, dst);
        }

        if (src != keys)
        {
            std::memcpy(keys, src, n * sizeof(std::uint64_t));
        }
    }

    template <std::size_t MaxItems = 2048>
    inline bool sort_entities_by_distance(
        const float* xs, const float* ys, const float* zs, const std::size_t n,
        const float ox, const float oy, const float oz, std::uint32_t* out_order) noexcept
    {
        if (n > MaxItems) return false;
        if (n == 0) return true;

        std::array<std::uint64_t, MaxItems> keys{};
        std::array<std::uint64_t, MaxItems> scratch{};
        if (!compute_dist_sq_avx2(xs, ys, zs, n, ox, oy, oz, keys.data()))
        {
            return false;
        }
        radix_sort_keys(keys.data(), scratch.data(), n);
        for (std::size_t i = 0; i < n; ++i)
        {
            out_order[i] = static_cast<std::uint32_t>(keys[i] & 0xFFFFFFFFull);
        }
        return true;
    }
}
