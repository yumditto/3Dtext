#include "text3d/contour_loop.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace text3d {

std::vector<float> contour_loop_positions(const Contour& c) {
    const size_t n = c.size();
    std::vector<float> u(n, 0.0f);
    if (n < 3) return u;
    // 始まり: 一番上 (y が最小)、同じなら一番左
    size_t start = 0;
    for (size_t i = 1; i < n; ++i) {
        if (c[i].y < c[start].y || (c[i].y == c[start].y && c[i].x < c[start].x)) start = i;
    }
    // 外側の輪郭 (signed_area > 0) は並び順が画面上で時計回り。穴は逆に数える
    const bool forward = signed_area(c) >= 0.0f;
    double total = 0.0;
    for (size_t i = 0; i < n; ++i) total += static_cast<double>(length(c[(i + 1) % n] - c[i]));
    if (!(total > 0.0)) return u;
    double acc = 0.0;
    for (size_t k = 0; k < n; ++k) {
        const size_t i = forward ? (start + k) % n : (start + n - k) % n;
        u[i] = static_cast<float>(acc / total);
        const size_t next = forward ? (i + 1) % n : (i + n - 1) % n;
        acc += static_cast<double>(length(c[next] - c[i]));
    }
    return u;
}

float loop_unwrap(float ref, float value) {
    if (value - ref > 0.5f) return value - 1.0f;
    if (ref - value > 0.5f) return value + 1.0f;
    return value;
}

ContourLoopMap::ContourLoopMap(const std::vector<Contour>& contours) {
    for (const auto& c : contours) {
        const std::vector<float> u = contour_loop_positions(c);
        const size_t n = c.size();
        if (n < 3) continue;
        float perimeter = 0.0f;
        for (size_t i = 0; i < n; ++i) perimeter += length(c[(i + 1) % n] - c[i]);
        for (size_t i = 0; i < n; ++i) {
            const size_t j = (i + 1) % n;
            segments_.push_back({c[i], c[j], u[i], loop_unwrap(u[i], u[j]), perimeter});
        }
    }
    build_grid();
}

void ContourLoopMap::build_grid() {
    cols_ = rows_ = 0;
    cell_start_.clear();
    cell_items_.clear();
    if (segments_.empty()) return;
    Vec2 lo = segments_.front().a, hi = lo;
    for (const auto& s : segments_) {
        for (const Vec2 q : {s.a, s.b}) {
            if (!std::isfinite(q.x) || !std::isfinite(q.y)) return;  // 格子なし (全部の辺を調べる)
            lo = {std::min(lo.x, q.x), std::min(lo.y, q.y)};
            hi = {std::max(hi.x, q.x), std::max(hi.y, q.y)};
        }
    }
    // マスの数が辺の数と同じくらいになる大きさ (縦横それぞれ 1024 マスまで)
    const float w = hi.x - lo.x, h = hi.y - lo.y;
    const auto n = static_cast<float>(segments_.size());
    float cell = std::sqrt(std::max(w * h, 0.0f) / n);
    cell = std::max({cell, std::max(w, h) / 1024.0f, 1e-3f});
    grid_min_ = lo;
    cell_size_ = cell;
    cols_ = std::clamp(static_cast<int>(w / cell) + 1, 1, 1025);
    rows_ = std::clamp(static_cast<int>(h / cell) + 1, 1, 1025);
    const auto cell_of = [&](float v, float origin, int count) {
        return std::clamp(static_cast<int>(std::floor((v - origin) / cell_size_)), 0, count - 1);
    };
    // 辺の外接矩形が重なるマスすべてに入れる (数えてから詰める)
    const size_t cells = static_cast<size_t>(cols_) * static_cast<size_t>(rows_);
    std::vector<std::uint32_t> counts(cells + 1, 0);
    const auto for_cells = [&](const Segment& s, auto&& fn) {
        const int x0 = cell_of(std::min(s.a.x, s.b.x), grid_min_.x, cols_);
        const int x1 = cell_of(std::max(s.a.x, s.b.x), grid_min_.x, cols_);
        const int y0 = cell_of(std::min(s.a.y, s.b.y), grid_min_.y, rows_);
        const int y1 = cell_of(std::max(s.a.y, s.b.y), grid_min_.y, rows_);
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) fn(static_cast<size_t>(y) * static_cast<size_t>(cols_) + static_cast<size_t>(x));
        }
    };
    for (const auto& s : segments_) for_cells(s, [&](size_t c) { ++counts[c + 1]; });
    for (size_t c = 0; c < cells; ++c) counts[c + 1] += counts[c];
    cell_start_ = counts;
    cell_items_.resize(cell_start_.back());
    std::vector<std::uint32_t> fill(cell_start_.begin(), cell_start_.end() - 1);
    for (size_t i = 0; i < segments_.size(); ++i) {
        for_cells(segments_[i], [&](size_t c) { cell_items_[fill[c]++] = static_cast<std::uint32_t>(i); });
    }
}

void ContourLoopMap::consider(std::uint32_t index, Vec2 p, float& best_d, std::uint32_t& best_index, float& best_t) const {
    const Segment& s = segments_[index];
    const Vec2 ab = s.b - s.a;
    const float len2 = dot(ab, ab);
    const float t = len2 > 0.0f ? std::clamp(dot(p - s.a, ab) / len2, 0.0f, 1.0f) : 0.0f;
    const Vec2 q = s.a + ab * t;
    const Vec2 d = p - q;
    const float dd = dot(d, d);
    if (dd < best_d || (dd == best_d && index < best_index)) {
        best_d = dd;
        best_index = index;
        best_t = t;
    }
}

float ContourLoopMap::result(std::uint32_t best_index, float best_t, float* perimeter) const {
    float best_u = 0.0f;
    float best_perimeter = 0.0f;
    if (best_index < segments_.size()) {
        const Segment& s = segments_[best_index];
        best_u = s.ua + (s.ub - s.ua) * best_t;
        best_perimeter = s.perimeter;
    }
    if (perimeter) *perimeter = best_perimeter;
    best_u -= std::floor(best_u);
    return best_u;
}

float ContourLoopMap::lookup_exhaustive(Vec2 p, float* perimeter) const {
    float best_d = std::numeric_limits<float>::max();
    std::uint32_t best_index = std::numeric_limits<std::uint32_t>::max();
    float best_t = 0.0f;
    for (size_t i = 0; i < segments_.size(); ++i) consider(static_cast<std::uint32_t>(i), p, best_d, best_index, best_t);
    return result(best_index, best_t, perimeter);
}

float ContourLoopMap::lookup(Vec2 p, float* perimeter) const {
    if (cols_ <= 0 || !std::isfinite(p.x) || !std::isfinite(p.y)) return lookup_exhaustive(p, perimeter);
    float best_d = std::numeric_limits<float>::max();
    std::uint32_t best_index = std::numeric_limits<std::uint32_t>::max();
    float best_t = 0.0f;
    const auto clamp_cell = [](float v, int count) {
        return static_cast<int>(std::clamp(std::floor(v), 0.0f, static_cast<float>(count - 1)));
    };
    const int cx = clamp_cell((p.x - grid_min_.x) / cell_size_, cols_);
    const int cy = clamp_cell((p.y - grid_min_.y) / cell_size_, rows_);
    const auto visit = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= cols_ || y >= rows_) return;
        const size_t c = static_cast<size_t>(y) * static_cast<size_t>(cols_) + static_cast<size_t>(x);
        for (std::uint32_t k = cell_start_[c]; k < cell_start_[c + 1]; ++k) consider(cell_items_[k], p, best_d, best_index, best_t);
    };
    // まだ見ていないマスへの距離の下限。境目の丸め誤差の分だけ控えめに見る
    const float margin = cell_size_ * 1e-3f;
    for (int k = 0;; ++k) {
        // 中心から k マス離れた輪 (チェビシェフ距離 = k)
        if (k == 0) {
            visit(cx, cy);
        } else {
            for (int x = cx - k; x <= cx + k; ++x) {
                visit(x, cy - k);
                visit(x, cy + k);
            }
            for (int y = cy - k + 1; y <= cy + k - 1; ++y) {
                visit(cx - k, y);
                visit(cx + k, y);
            }
        }
        const bool more_left = cx - k > 0, more_right = cx + k < cols_ - 1;
        const bool more_up = cy - k > 0, more_down = cy + k < rows_ - 1;
        if (!more_left && !more_right && !more_up && !more_down) break;  // 全部見た
        float gap = std::numeric_limits<float>::max();
        if (more_left) gap = std::min(gap, p.x - (grid_min_.x + static_cast<float>(cx - k) * cell_size_));
        if (more_right) gap = std::min(gap, grid_min_.x + static_cast<float>(cx + k + 1) * cell_size_ - p.x);
        if (more_up) gap = std::min(gap, p.y - (grid_min_.y + static_cast<float>(cy - k) * cell_size_));
        if (more_down) gap = std::min(gap, grid_min_.y + static_cast<float>(cy + k + 1) * cell_size_ - p.y);
        gap -= margin;
        if (best_index < segments_.size() && gap > 0.0f && gap * gap > best_d) break;
    }
    return result(best_index, best_t, perimeter);
}

}  // namespace text3d
