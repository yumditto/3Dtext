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
}

float ContourLoopMap::lookup(Vec2 p, float* perimeter) const {
    float best_d = std::numeric_limits<float>::max();
    float best_u = 0.0f;
    float best_perimeter = 0.0f;
    for (const auto& s : segments_) {
        const Vec2 ab = s.b - s.a;
        const float len2 = dot(ab, ab);
        const float t = len2 > 0.0f ? std::clamp(dot(p - s.a, ab) / len2, 0.0f, 1.0f) : 0.0f;
        const Vec2 q = s.a + ab * t;
        const Vec2 d = p - q;
        const float dd = dot(d, d);
        if (dd < best_d) {
            best_d = dd;
            best_u = s.ua + (s.ub - s.ua) * t;
            best_perimeter = s.perimeter;
        }
    }
    if (perimeter) *perimeter = best_perimeter;
    best_u -= std::floor(best_u);
    return best_u;
}

}  // namespace text3d
