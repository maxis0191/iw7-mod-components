#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace flow_field
{
    template <std::size_t GridW = 128, std::size_t GridH = 128>
    class field
    {
        static_assert(GridW > 0 && GridH > 0 && GridW <= 255 && GridH <= 255 && (GridW * GridH) < 0xFFFFu,
            "Grid dimensions must be 1..255 and cell_count < 65535");

    public:
        static constexpr std::size_t cell_count = GridW * GridH;
        static constexpr std::uint16_t invalid_idx = 0xFFFFu;
        static constexpr std::uint32_t inf_cost = 0x3FFFFFFFu;
        static constexpr std::uint32_t card_cost = 10u;
        static constexpr std::uint32_t diag_cost = 14u;
        static constexpr std::size_t dial_buckets = 32u; // > diag_cost + 1

        void configure(const float min_x, const float min_y, const float cell_size) noexcept
        {
            min_x_ = min_x;
            min_y_ = min_y;
            cell_size_ = cell_size > 1.0f ? cell_size : 64.0f;
            inv_cell_size_ = 1.0f / cell_size_;
        }

        void clear_obstacles() noexcept
        {
            ++obs_epoch_;
            if (obs_epoch_ == 0u)
            {
                obs_stamp_.fill(0u);
                obs_epoch_ = 1u;
            }
        }

        void set_blocked(const std::size_t cx, const std::size_t cy, const bool blocked = true) noexcept
        {
            if (cx >= GridW || cy >= GridH) return;
            const std::size_t idx = cy * GridW + cx;
            obs_stamp_[idx] = blocked ? obs_epoch_ : 0u;
        }

        void stamp_world_box(const float x0, const float y0, const float x1, const float y1) noexcept
        {
            if (!std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(x1) || !std::isfinite(y1)) return;
            const float lo_x = std::floor((std::min(x0, x1) - min_x_) * inv_cell_size_);
            const float hi_x = std::floor((std::max(x0, x1) - min_x_) * inv_cell_size_);
            const float lo_y = std::floor((std::min(y0, y1) - min_y_) * inv_cell_size_);
            const float hi_y = std::floor((std::max(y0, y1) - min_y_) * inv_cell_size_);
            if (!std::isfinite(lo_x) || !std::isfinite(hi_x) || !std::isfinite(lo_y) || !std::isfinite(hi_y)) return;

            const float max_x = static_cast<float>(GridW - 1);
            const float max_y = static_cast<float>(GridH - 1);
            if (hi_x < 0.0f || lo_x > max_x || hi_y < 0.0f || lo_y > max_y) return;

            const int ix0 = static_cast<int>(std::clamp(lo_x, 0.0f, max_x));
            const int ix1 = static_cast<int>(std::clamp(hi_x, 0.0f, max_x));
            const int iy0 = static_cast<int>(std::clamp(lo_y, 0.0f, max_y));
            const int iy1 = static_cast<int>(std::clamp(hi_y, 0.0f, max_y));
            for (int y = iy0; y <= iy1; ++y)
            {
                for (int x = ix0; x <= ix1; ++x)
                {
                    obs_stamp_[static_cast<std::size_t>(y) * GridW + static_cast<std::size_t>(x)] = obs_epoch_;
                }
            }
        }

        bool is_blocked_cell(const std::size_t cx, const std::size_t cy) const noexcept
        {
            if (cx >= GridW || cy >= GridH) return true;
            return obs_stamp_[cy * GridW + cx] == obs_epoch_;
        }

        int world_to_cell_x(const float x) const noexcept
        {
            if (!std::isfinite(x)) return -1;
            const float f = std::floor((x - min_x_) * inv_cell_size_);
            if (!std::isfinite(f) || f < -1048576.0f || f > 1048576.0f) return f < 0.0f ? -1 : static_cast<int>(GridW);
            return static_cast<int>(f);
        }

        int world_to_cell_y(const float y) const noexcept
        {
            if (!std::isfinite(y)) return -1;
            const float f = std::floor((y - min_y_) * inv_cell_size_);
            if (!std::isfinite(f) || f < -1048576.0f || f > 1048576.0f) return f < 0.0f ? -1 : static_cast<int>(GridH);
            return static_cast<int>(f);
        }

        // Multi-source geodesic wavefront solved once per tick in O(cells) via fixed Dial buckets (0 heap allocs).
        std::size_t solve(const float* target_xs, const float* target_ys, const std::size_t num_targets) noexcept
        {
            ++wave_epoch_;
            if (wave_epoch_ == 0u)
            {
                visit_stamp_.fill(0u);
                queued_epoch_.fill(0u);
                wave_epoch_ = 1u;
            }

            std::array<std::uint16_t, dial_buckets> heads{};
            heads.fill(invalid_idx);

            std::uint32_t max_cost_seen = 0u;
            std::size_t seeded = 0;

            auto unlink_cell = [&](const std::size_t idx) noexcept {
                if (queued_epoch_[idx] != wave_epoch_) return;
                const std::size_t b = bucket_of_[idx];
                const std::uint16_t p = prev_[idx];
                const std::uint16_t nx = next_[idx];
                if (p != invalid_idx) next_[p] = nx;
                else heads[b] = nx;
                if (nx != invalid_idx) prev_[nx] = p;
                queued_epoch_[idx] = 0u;
            };

            auto set_dist = [&](const std::size_t idx, const std::uint32_t d) noexcept {
                visit_stamp_[idx] = wave_epoch_;
                cost_[idx] = d;
            };

            auto push_cell = [&](const std::size_t idx, const std::uint32_t d) noexcept {
                unlink_cell(idx);
                const std::size_t b = d % dial_buckets;
                const std::uint16_t old_head = heads[b];
                prev_[idx] = invalid_idx;
                next_[idx] = old_head;
                if (old_head != invalid_idx) prev_[old_head] = static_cast<std::uint16_t>(idx);
                heads[b] = static_cast<std::uint16_t>(idx);
                bucket_of_[idx] = static_cast<std::uint16_t>(b);
                queued_epoch_[idx] = wave_epoch_;
                if (d > max_cost_seen) max_cost_seen = d;
            };

            for (std::size_t t = 0; t < num_targets; ++t)
            {
                if (!std::isfinite(target_xs[t]) || !std::isfinite(target_ys[t])) continue;
                const float fx = std::floor((target_xs[t] - min_x_) * inv_cell_size_);
                const float fy = std::floor((target_ys[t] - min_y_) * inv_cell_size_);
                if (!std::isfinite(fx) || !std::isfinite(fy)) continue;
                const int cx = static_cast<int>(std::clamp(fx, 0.0f, static_cast<float>(GridW - 1)));
                const int cy = static_cast<int>(std::clamp(fy, 0.0f, static_cast<float>(GridH - 1)));
                const std::size_t idx = static_cast<std::size_t>(cy) * GridW + static_cast<std::size_t>(cx);
                if (visit_stamp_[idx] == wave_epoch_ && cost_[idx] == 0u) continue;
                set_dist(idx, 0u);
                push_cell(idx, 0u);
                ++seeded;
            }
            if (seeded == 0) return 0;

            static constexpr int dx[8] = {1, -1, 0, 0, 1, 1, -1, -1};
            static constexpr int dy[8] = {0, 0, 1, -1, 1, -1, 1, -1};

            std::size_t expanded = 0;
            for (std::uint32_t d = 0u; d <= max_cost_seen; ++d)
            {
                const std::size_t b = d % dial_buckets;
                while (heads[b] != invalid_idx)
                {
                    const std::uint16_t cur = heads[b];
                    unlink_cell(cur);
                    const std::uint32_t cur_d = cost_[cur];
                    if (cur_d == d)
                    {
                        ++expanded;
                        const int cx = static_cast<int>(cur % GridW);
                        const int cy = static_cast<int>(cur / GridW);

                        for (int dir = 0; dir < 8; ++dir)
                        {
                            const int nx = cx + dx[dir];
                            const int ny = cy + dy[dir];
                            if (nx < 0 || ny < 0 || nx >= static_cast<int>(GridW) || ny >= static_cast<int>(GridH)) continue;
                            const std::size_t nidx = static_cast<std::size_t>(ny) * GridW + static_cast<std::size_t>(nx);
                            if (obs_stamp_[nidx] == obs_epoch_) continue;

                            if (dir >= 4)
                            {
                                // Prevent corner-cutting across orthogonal walls
                                const std::size_t ax = static_cast<std::size_t>(cy) * GridW + static_cast<std::size_t>(nx);
                                const std::size_t ay = static_cast<std::size_t>(ny) * GridW + static_cast<std::size_t>(cx);
                                if (obs_stamp_[ax] == obs_epoch_ || obs_stamp_[ay] == obs_epoch_) continue;
                            }

                            const std::uint32_t step = (dir < 4) ? card_cost : diag_cost;
                            const std::uint32_t nd = d + step;
                            const std::uint32_t old_d = (visit_stamp_[nidx] == wave_epoch_) ? cost_[nidx] : inf_cost;
                            if (nd < old_d)
                            {
                                set_dist(nidx, nd);
                                push_cell(nidx, nd);
                            }
                        }
                    }
                }
            }
            return expanded;
        }

        bool sample(const float x, const float y, float& out_vx, float& out_vy, float& out_dist_units) const noexcept
        {
            out_vx = 0.0f;
            out_vy = 0.0f;
            out_dist_units = std::numeric_limits<float>::infinity();
            if (!std::isfinite(x) || !std::isfinite(y)) return false;

            const float fx = std::floor((x - min_x_) * inv_cell_size_);
            const float fy = std::floor((y - min_y_) * inv_cell_size_);
            if (!(fx >= 0.0f && fx < static_cast<float>(GridW) && fy >= 0.0f && fy < static_cast<float>(GridH)))
            {
                return false;
            }
            const int cx = static_cast<int>(fx);
            const int cy = static_cast<int>(fy);

            const std::size_t idx = static_cast<std::size_t>(cy) * GridW + static_cast<std::size_t>(cx);
            if (visit_stamp_[idx] != wave_epoch_) return false;

            const std::uint32_t here = cost_[idx];
            out_dist_units = (static_cast<float>(here) / static_cast<float>(card_cost)) * cell_size_;
            if (here == 0u) return true;

            static constexpr int dx[8] = {1, -1, 0, 0, 1, 1, -1, -1};
            static constexpr int dy[8] = {0, 0, 1, -1, 1, -1, 1, -1};
            std::uint32_t best_via = inf_cost;
            int best_dx = 0;
            int best_dy = 0;
            for (int dir = 0; dir < 8; ++dir)
            {
                const int nx = cx + dx[dir];
                const int ny = cy + dy[dir];
                if (nx < 0 || ny < 0 || nx >= static_cast<int>(GridW) || ny >= static_cast<int>(GridH)) continue;
                const std::size_t nidx = static_cast<std::size_t>(ny) * GridW + static_cast<std::size_t>(nx);
                if (visit_stamp_[nidx] != wave_epoch_ || obs_stamp_[nidx] == obs_epoch_) continue;
                if (dir >= 4)
                {
                    const std::size_t ax = static_cast<std::size_t>(cy) * GridW + static_cast<std::size_t>(nx);
                    const std::size_t ay = static_cast<std::size_t>(ny) * GridW + static_cast<std::size_t>(cx);
                    if (obs_stamp_[ax] == obs_epoch_ || obs_stamp_[ay] == obs_epoch_) continue;
                }
                const std::uint32_t step = (dir < 4) ? card_cost : diag_cost;
                const std::uint32_t via = cost_[nidx] + step;
                if (cost_[nidx] < here && via < best_via)
                {
                    best_via = via;
                    best_dx = dx[dir];
                    best_dy = dy[dir];
                }
            }
            if (best_dx == 0 && best_dy == 0) return false;
            const float inv = (best_dx != 0 && best_dy != 0) ? 0.70710678f : 1.0f;
            out_vx = static_cast<float>(best_dx) * inv;
            out_vy = static_cast<float>(best_dy) * inv;
            return true;
        }

    private:
        float min_x_ = -4096.0f;
        float min_y_ = -4096.0f;
        float cell_size_ = 64.0f;
        float inv_cell_size_ = 1.0f / 64.0f;

        std::uint32_t obs_epoch_ = 1u;
        std::uint32_t wave_epoch_ = 1u;
        std::array<std::uint32_t, cell_count> obs_stamp_{};
        std::array<std::uint32_t, cell_count> visit_stamp_{};
        std::array<std::uint32_t, cell_count> queued_epoch_{};
        std::array<std::uint32_t, cell_count> cost_{};
        std::array<std::uint16_t, cell_count> prev_{};
        std::array<std::uint16_t, cell_count> next_{};
        std::array<std::uint16_t, cell_count> bucket_of_{};
    };
}
