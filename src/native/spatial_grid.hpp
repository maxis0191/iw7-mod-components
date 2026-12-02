#pragma once

#include <immintrin.h>
#include <intrin.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

namespace spatial_grid
{
    inline bool cpu_has_avx2() noexcept
    {
        static const bool supported = []() -> bool
        {
            int info[4]{};
            __cpuid(info, 0);
            if (info[0] < 7) return false;
            __cpuid(info, 1);
            const bool osxsave = (info[2] & (1 << 27)) != 0;
            const bool avx = (info[2] & (1 << 28)) != 0;
            if (!osxsave || !avx) return false;
            if ((_xgetbv(0) & 0x6) != 0x6) return false;
            __cpuidex(info, 7, 0);
            return (info[1] & (1 << 5)) != 0;
        }();
        return supported;
    }
    inline constexpr float max_coord = 1.0e6f;

    inline bool valid_coord(const float v) noexcept
    {
        return std::isfinite(v) && std::fabs(v) <= max_coord;
    }

    inline bool valid_point(const float x, const float y, const float z) noexcept
    {
        return valid_coord(x) && valid_coord(y) && valid_coord(z);
    }

    inline std::int32_t cell_coord(const float v, const float cell_size) noexcept
    {
        const float clamped = std::clamp(v, -max_coord, max_coord);
        return static_cast<std::int32_t>(std::floor(clamped / cell_size));
    }

    inline std::size_t hash_cell(const std::int32_t cx, const std::int32_t cy, const std::size_t mask) noexcept
    {
        const auto ux = static_cast<std::uint32_t>(cx);
        const auto uy = static_cast<std::uint32_t>(cy);
        return static_cast<std::size_t>((ux * 73856093u) ^ (uy * 19349663u)) & mask;
    }

    // L1-resident SoA spatial hash grid with O(1) zero-memset epoch clearing and AVX2 8-wide queries.
    template <std::size_t MaxEntities = 2048, std::size_t Buckets = 1024>
    class grid
    {
        static_assert(Buckets >= 64 && (Buckets & (Buckets - 1)) == 0, "Buckets must be >= 64 and power of two");
        static_assert(MaxEntities <= 32767, "int16_t index space");

    public:
        static constexpr float default_cell_size = 128.0f;

        alignas(32) float x[MaxEntities]{};
        alignas(32) float y[MaxEntities]{};
        alignas(32) float z[MaxEntities]{};
        alignas(32) float radius[MaxEntities]{};
        std::uint16_t entnum[MaxEntities]{};
        std::uint16_t flags[MaxEntities]{};

    private:
        std::uint32_t cell_epoch_[Buckets]{};
        std::int16_t cell_head_[Buckets]{};
        std::int16_t next_[MaxEntities]{};
        std::uint32_t epoch_ = 1;
        std::size_t count_ = 0;
        float cell_size_ = default_cell_size;
        float max_radius_ = 0.0f;

    public:
        explicit grid(const float cell_size = default_cell_size) noexcept
            : cell_size_(cell_size > 1.0f ? cell_size : default_cell_size)
        {
        }

        void clear() noexcept
        {
            count_ = 0;
            max_radius_ = 0.0f;
            ++epoch_;
            if (epoch_ == 0)
            {
                std::memset(cell_epoch_, 0, sizeof(cell_epoch_));
                epoch_ = 1;
            }
        }

        std::size_t size() const noexcept { return count_; }
        std::size_t capacity() const noexcept { return MaxEntities; }

        bool insert(const std::uint16_t entity_id, const std::uint16_t entity_flags,
            const float px, const float py, const float pz, const float pradius = 0.0f) noexcept
        {
            if (count_ >= MaxEntities || !valid_point(px, py, pz))
            {
                return false;
            }
            const auto idx = static_cast<std::int16_t>(count_);
            x[count_] = px;
            y[count_] = py;
            z[count_] = pz;
            const float r = (std::isfinite(pradius) && pradius > 0.0f) ? std::min(pradius, max_coord) : 0.0f;
            radius[count_] = r;
            if (r > max_radius_) max_radius_ = r;
            entnum[count_] = entity_id;
            flags[count_] = entity_flags;

            const auto b = hash_cell(cell_coord(px, cell_size_), cell_coord(py, cell_size_), Buckets - 1);
            if (cell_epoch_[b] != epoch_)
            {
                cell_epoch_[b] = epoch_;
                cell_head_[b] = -1;
            }
            next_[count_] = cell_head_[b];
            cell_head_[b] = idx;
            ++count_;
            return true;
        }

        // Exact 3D sphere query (optional entity radius inclusion when add_entity_radius=true).
        // Returns number of matched entities written to out_entnums (up to max_out).
        std::size_t query_sphere(const float qx, const float qy, const float qz, const float r,
            const std::uint16_t mask, std::uint16_t* out_entnums, const std::size_t max_out,
            const bool add_entity_radius = false) const noexcept
        {
            if (count_ == 0 || !valid_point(qx, qy, qz) || !std::isfinite(r) || r < 0.0f || r > max_coord || max_out == 0)
            {
                return 0;
            }

            const float pad = add_entity_radius ? std::min(max_radius_, max_coord) : 0.0f;
            const float search_xy = r + pad;
            const auto min_cx = cell_coord(qx - search_xy, cell_size_);
            const auto max_cx = cell_coord(qx + search_xy, cell_size_);
            const auto min_cy = cell_coord(qy - search_xy, cell_size_);
            const auto max_cy = cell_coord(qy + search_xy, cell_size_);
            const auto span_x = static_cast<std::int64_t>(max_cx) - static_cast<std::int64_t>(min_cx) + 1;
            const auto span_y = static_cast<std::int64_t>(max_cy) - static_cast<std::int64_t>(min_cy) + 1;

            if (span_x > 0 && span_y > 0 && span_x <= 8 && span_y <= 8 && span_x * span_y <= 64)
            {
                std::uint64_t visited[Buckets / 64]{};
                const float r_sq = r * r;
                std::size_t out_count = 0;

                for (auto cy = min_cy; cy <= max_cy; ++cy)
                {
                    for (auto cx = min_cx; cx <= max_cx; ++cx)
                    {
                        const auto b = hash_cell(cx, cy, Buckets - 1);
                        const auto word = b >> 6;
                        const auto bit = 1ull << (b & 63);
                        if (visited[word] & bit) continue;
                        visited[word] |= bit;

                        if (cell_epoch_[b] != epoch_) continue;
                        for (std::int16_t idx = cell_head_[b]; idx >= 0; idx = next_[idx])
                        {
                            if (mask && (flags[idx] & mask) == 0) continue;
                            const float dx = x[idx] - qx;
                            const float dy = y[idx] - qy;
                            const float dz = z[idx] - qz;
                            const float dist_sq = dx * dx + dy * dy + dz * dz;
                            const float lim = add_entity_radius ? (r + radius[idx]) : r;
                            if (dist_sq <= (add_entity_radius ? lim * lim : r_sq))
                            {
                                out_entnums[out_count++] = entnum[idx];
                                if (out_count >= max_out) return out_count;
                            }
                        }
                    }
                }
                return out_count;
            }

            return query_sphere_simd(qx, qy, qz, r, mask, out_entnums, max_out, add_entity_radius);
        }

        // AVX2 8-wide SoA sweep over all live entities.
        std::size_t query_sphere_simd(const float qx, const float qy, const float qz, const float r,
            const std::uint16_t mask, std::uint16_t* out_entnums, const std::size_t max_out,
            const bool add_entity_radius = false) const noexcept
        {
            if (count_ == 0 || !valid_point(qx, qy, qz) || !std::isfinite(r) || r < 0.0f || max_out == 0) return 0;

            const float r_sq = r * r;
            std::size_t out_count = 0;
            std::size_t i = 0;
            if (cpu_has_avx2())
            {
                const __m256 vqx = _mm256_set1_ps(qx);
                const __m256 vqy = _mm256_set1_ps(qy);
                const __m256 vqz = _mm256_set1_ps(qz);
                const __m256 vr = _mm256_set1_ps(r);
                const __m256 vr_sq = _mm256_set1_ps(r_sq);

                for (; i + 8 <= count_; i += 8)
                {
                    const __m256 dx = _mm256_sub_ps(_mm256_load_ps(x + i), vqx);
                    const __m256 dy = _mm256_sub_ps(_mm256_load_ps(y + i), vqy);
                    const __m256 dz = _mm256_sub_ps(_mm256_load_ps(z + i), vqz);
                    const __m256 d2 = _mm256_add_ps(
                        _mm256_add_ps(_mm256_mul_ps(dx, dx), _mm256_mul_ps(dy, dy)),
                        _mm256_mul_ps(dz, dz));

                    __m256 cmp;
                    if (add_entity_radius)
                    {
                        const __m256 lim = _mm256_add_ps(vr, _mm256_load_ps(radius + i));
                        cmp = _mm256_cmp_ps(d2, _mm256_mul_ps(lim, lim), _CMP_LE_OQ);
                    }
                    else
                    {
                        cmp = _mm256_cmp_ps(d2, vr_sq, _CMP_LE_OQ);
                    }

                    int bits = _mm256_movemask_ps(cmp);
                    while (bits)
                    {
                        const unsigned lane = static_cast<unsigned>(bits & -bits);
                        unsigned bit_idx = 0;
                        while ((lane >> bit_idx) > 1u) ++bit_idx;
                        bits &= (bits - 1);

                        const std::size_t idx = i + bit_idx;
                        if (mask && (flags[idx] & mask) == 0) continue;
                        out_entnums[out_count++] = entnum[idx];
                        if (out_count >= max_out) return out_count;
                    }
                }
            }

            for (; i < count_; ++i)
            {
                if (mask && (flags[i] & mask) == 0) continue;
                const float dx = x[i] - qx;
                const float dy = y[i] - qy;
                const float dz = z[i] - qz;
                const float d2 = dx * dx + dy * dy + dz * dz;
                const float lim = add_entity_radius ? (r + radius[i]) : r;
                if (d2 <= (add_entity_radius ? lim * lim : r_sq))
                {
                    out_entnums[out_count++] = entnum[i];
                    if (out_count >= max_out) return out_count;
                }
            }
            return out_count;
        }

        // Exact 3D cone query (Thunder Wall / Shockwave / Cone abilities).
        std::size_t query_cone(const float qx, const float qy, const float qz,
            const float dir_x, const float dir_y, const float dir_z,
            const float cos_half_angle, const float r, const std::uint16_t mask,
            std::uint16_t* out_entnums, const std::size_t max_out) const noexcept
        {
            if (count_ == 0 || !valid_point(qx, qy, qz) || !std::isfinite(r) || r < 0.0f ||
                !std::isfinite(cos_half_angle) || max_out == 0 ||
                !std::isfinite(dir_x) || !std::isfinite(dir_y) || !std::isfinite(dir_z))
            {
                return 0;
            }

            const float max_c = std::max({std::fabs(dir_x), std::fabs(dir_y), std::fabs(dir_z)});
            if (!(max_c > 1e-6f)) return 0;
            const float sx = dir_x / max_c;
            const float sy = dir_y / max_c;
            const float sz = dir_z / max_c;
            const float slen = std::sqrt(sx * sx + sy * sy + sz * sz);
            if (!(slen > 0.0f) || !std::isfinite(slen)) return 0;
            const float nx = sx / slen;
            const float ny = sy / slen;
            const float nz = sz / slen;

            std::size_t out_count = 0;
            std::size_t i = 0;
            if (cpu_has_avx2())
            {
                const __m256 vqx = _mm256_set1_ps(qx);
                const __m256 vqy = _mm256_set1_ps(qy);
                const __m256 vqz = _mm256_set1_ps(qz);
                const __m256 vnx = _mm256_set1_ps(nx);
                const __m256 vny = _mm256_set1_ps(ny);
                const __m256 vnz = _mm256_set1_ps(nz);
                const __m256 vr_sq = _mm256_set1_ps(r * r);

                for (; i + 8 <= count_; i += 8)
                {
                    const __m256 dx = _mm256_sub_ps(_mm256_load_ps(x + i), vqx);
                    const __m256 dy = _mm256_sub_ps(_mm256_load_ps(y + i), vqy);
                    const __m256 dz = _mm256_sub_ps(_mm256_load_ps(z + i), vqz);
                    const __m256 d2 = _mm256_add_ps(
                        _mm256_add_ps(_mm256_mul_ps(dx, dx), _mm256_mul_ps(dy, dy)),
                        _mm256_mul_ps(dz, dz));
                    const __m256 in_r = _mm256_cmp_ps(d2, vr_sq, _CMP_LE_OQ);
                    int bits = _mm256_movemask_ps(in_r);
                    if (!bits) continue;

                    const __m256 dot = _mm256_add_ps(
                        _mm256_add_ps(_mm256_mul_ps(dx, vnx), _mm256_mul_ps(dy, vny)),
                        _mm256_mul_ps(dz, vnz));

                    alignas(32) float d2_lane[8]{};
                    alignas(32) float dot_lane[8]{};
                    _mm256_store_ps(d2_lane, d2);
                    _mm256_store_ps(dot_lane, dot);

                    while (bits)
                    {
                        const unsigned lane = static_cast<unsigned>(bits & -bits);
                        unsigned bit_idx = 0;
                        while ((lane >> bit_idx) > 1u) ++bit_idx;
                        bits &= (bits - 1);

                        const std::size_t idx = i + bit_idx;
                        if (mask && (flags[idx] & mask) == 0) continue;
                        const float dist2 = d2_lane[bit_idx];
                        if (dist2 == 0.0f)
                        {
                            out_entnums[out_count++] = entnum[idx];
                            if (out_count >= max_out) return out_count;
                            continue;
                        }
                        const float d = dot_lane[bit_idx];
                        if (cos_half_angle >= 0.0f && d < 0.0f) continue;
                        const float lhs = d >= 0.0f ? (d * d) : -(d * d);
                        const float rhs = (cos_half_angle >= 0.0f ? (cos_half_angle * cos_half_angle) : -(cos_half_angle * cos_half_angle)) * dist2;
                        if (lhs >= rhs)
                        {
                            out_entnums[out_count++] = entnum[idx];
                            if (out_count >= max_out) return out_count;
                        }
                    }
                }
            }

            const float r_sq = r * r;
            const float rhs_cos = cos_half_angle >= 0.0f ? (cos_half_angle * cos_half_angle) : -(cos_half_angle * cos_half_angle);
            for (; i < count_; ++i)
            {
                if (mask && (flags[i] & mask) == 0) continue;
                const float dx = x[i] - qx;
                const float dy = y[i] - qy;
                const float dz = z[i] - qz;
                const float dist2 = dx * dx + dy * dy + dz * dz;
                if (dist2 > r_sq) continue;
                if (dist2 == 0.0f)
                {
                    out_entnums[out_count++] = entnum[i];
                    if (out_count >= max_out) return out_count;
                    continue;
                }
                const float d = dx * nx + dy * ny + dz * nz;
                if (cos_half_angle >= 0.0f && d < 0.0f) continue;
                const float lhs = d >= 0.0f ? (d * d) : -(d * d);
                if (lhs >= rhs_cos * dist2)
                {
                    out_entnums[out_count++] = entnum[i];
                    if (out_count >= max_out) return out_count;
                }
            }
            return out_count;
        }

        // Exact nearest matching entity within max_r (returns 0xFFFF if none).
        std::uint16_t query_nearest(const float qx, const float qy, const float qz, const float max_r,
            const std::uint16_t mask, float* out_dist_sq = nullptr,
            const std::uint16_t exclude_entnum = 0xFFFFu) const noexcept
        {
            if (count_ == 0 || !valid_point(qx, qy, qz) || !std::isfinite(max_r) || max_r < 0.0f) return 0xFFFFu;

            float best_sq = max_r * max_r;
            std::uint16_t best_ent = 0xFFFFu;
            bool found = false;

            std::size_t i = 0;
            if (cpu_has_avx2())
            {
                const __m256 vqx = _mm256_set1_ps(qx);
                const __m256 vqy = _mm256_set1_ps(qy);
                const __m256 vqz = _mm256_set1_ps(qz);
                __m256 vbest = _mm256_set1_ps(best_sq);

                for (; i + 8 <= count_; i += 8)
                {
                    const __m256 dx = _mm256_sub_ps(_mm256_load_ps(x + i), vqx);
                    const __m256 dy = _mm256_sub_ps(_mm256_load_ps(y + i), vqy);
                    const __m256 dz = _mm256_sub_ps(_mm256_load_ps(z + i), vqz);
                    const __m256 d2 = _mm256_add_ps(
                        _mm256_add_ps(_mm256_mul_ps(dx, dx), _mm256_mul_ps(dy, dy)),
                        _mm256_mul_ps(dz, dz));
                    int bits = _mm256_movemask_ps(_mm256_cmp_ps(d2, vbest, _CMP_LE_OQ));
                    if (!bits) continue;

                    alignas(32) float d2_lane[8]{};
                    _mm256_store_ps(d2_lane, d2);
                    while (bits)
                    {
                        const unsigned lane = static_cast<unsigned>(bits & -bits);
                        unsigned bit_idx = 0;
                        while ((lane >> bit_idx) > 1u) ++bit_idx;
                        bits &= (bits - 1);

                        const std::size_t idx = i + bit_idx;
                        if (mask && (flags[idx] & mask) == 0) continue;
                        if (exclude_entnum != 0xFFFFu && entnum[idx] == exclude_entnum) continue;
                        const float d = d2_lane[bit_idx];
                        if (!found || d < best_sq || (d == best_sq && entnum[idx] < best_ent))
                        {
                            found = true;
                            best_sq = d;
                            best_ent = entnum[idx];
                            vbest = _mm256_set1_ps(best_sq);
                        }
                    }
                }
            }

            for (; i < count_; ++i)
            {
                if (mask && (flags[i] & mask) == 0) continue;
                if (exclude_entnum != 0xFFFFu && entnum[i] == exclude_entnum) continue;
                const float dx = x[i] - qx;
                const float dy = y[i] - qy;
                const float dz = z[i] - qz;
                const float d = dx * dx + dy * dy + dz * dz;
                if (d <= best_sq && (!found || d < best_sq || (d == best_sq && entnum[i] < best_ent)))
                {
                    found = true;
                    best_sq = d;
                    best_ent = entnum[i];
                }
            }

            if (found && out_dist_sq) *out_dist_sq = best_sq;
            return best_ent;
        }
    };
}
