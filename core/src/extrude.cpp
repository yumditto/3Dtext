#include "text3d/extrude.hpp"

#include <algorithm>
#include <cmath>

namespace text3d {

namespace {

constexpr float kMinEdgeLength = 1e-5f;

Vec3 to_vec3(Vec2 p, float z) { return {p.x, p.y, z}; }

// 辺 a→b の外向き 2D 法線 (規約: 塗りつぶし領域は進行方向の右 → 外側は左)。
// y 下向き画面で 進行方向 d の左は (d.y, -d.x)
Vec2 edge_outward_normal(Vec2 a, Vec2 b) {
    const Vec2 d = b - a;
    const float len = length(d);
    if (len < kMinEdgeLength) return {};
    return Vec2{d.y, -d.x} * (1.0f / len);
}

Vec2 normalize2(Vec2 v) {
    const float len = length(v);
    return len > 0.0f ? v * (1.0f / len) : v;
}

void add_walls(TriangleList& out, const Contour& raw, const ExtrudeParams& params, Vec2 offset) {
    // 長さゼロの辺を取り除いた輪郭で作る
    Contour c;
    c.reserve(raw.size());
    for (const auto& p : raw) {
        if (c.empty() || length(p - c.back()) >= kMinEdgeLength) c.push_back(p);
    }
    while (c.size() > 1 && length(c.back() - c.front()) < kMinEdgeLength) c.pop_back();
    const size_t n = c.size();
    if (n < 3) return;

    std::vector<Vec2> edge_normal(n);  // 辺 i = c[i] → c[i+1]
    for (size_t i = 0; i < n; ++i) edge_normal[i] = edge_outward_normal(c[i], c[(i + 1) % n]);

    // 頂点 i で前後の辺 (i-1, i) を滑らかにつなぐか
    const float cos_limit = std::cos(std::clamp(params.smooth_angle_deg, 0.0f, 180.0f) * 3.14159265358979f / 180.0f);
    std::vector<Vec2> vertex_normal(n);
    std::vector<bool> smooth(n);
    for (size_t i = 0; i < n; ++i) {
        const Vec2 prev = edge_normal[(i + n - 1) % n];
        const Vec2 next = edge_normal[i];
        smooth[i] = dot(prev, next) >= cos_limit;
        vertex_normal[i] = normalize2(prev + next);
        if (length(vertex_normal[i]) == 0.0f) smooth[i] = false;  // 折り返し (180度) は平均できない
    }

    const float zf = -params.depth * 0.5f;
    const float zb = params.depth * 0.5f;
    const ColorRGBA col = params.side_color;
    out.reserve(out.size() + n * 6);
    for (size_t i = 0; i < n; ++i) {
        const size_t j = (i + 1) % n;
        const Vec2 en = edge_normal[i];
        const Vec2 n0 = smooth[i] ? vertex_normal[i] : en;
        const Vec2 n1 = smooth[j] ? vertex_normal[j] : en;
        const Vec3 nn0{n0.x, n0.y, 0.0f};
        const Vec3 nn1{n1.x, n1.y, 0.0f};
        const Vec2 p0 = c[i] + offset;
        const Vec2 p1 = c[j] + offset;
        const MeshVertex v0f{to_vec3(p0, zf), nn0, col};
        const MeshVertex v0b{to_vec3(p0, zb), nn0, col};
        const MeshVertex v1f{to_vec3(p1, zf), nn1, col};
        const MeshVertex v1b{to_vec3(p1, zb), nn1, col};
        // 外から見て時計回り (winding_normal が外向き法線の逆向き) になる順
        out.insert(out.end(), {v0f, v1b, v1f, v0f, v0b, v1b});
    }
}

}  // namespace

ExtrudedGlyph extrude(const FlatShape& shape, const ExtrudeParams& params, Vec2 offset) {
    ExtrudedGlyph g;
    if (shape.empty()) return g;

    const float depth = std::isfinite(params.depth) ? std::max(params.depth, 0.0f) : 0.0f;
    ExtrudeParams p = params;
    p.depth = depth;
    const float zf = -depth * 0.5f;
    const float zb = depth * 0.5f;

    // 前面 (-z を向く): tessellate() の三角形は手前から見て時計回りなのでそのまま
    // 背面 (+z を向く): 奥から見ると左右が反転するので頂点順を逆にする
    const size_t tri_count = shape.cap_indices.size() / 3;
    g.caps.reserve(tri_count * 6);
    for (size_t t = 0; t < tri_count; ++t) {
        const Vec2 a = shape.cap_vertices[shape.cap_indices[t * 3 + 0]] + offset;
        const Vec2 b = shape.cap_vertices[shape.cap_indices[t * 3 + 1]] + offset;
        const Vec2 c = shape.cap_vertices[shape.cap_indices[t * 3 + 2]] + offset;
        const Vec3 nf{0.0f, 0.0f, -1.0f};
        g.caps.push_back({to_vec3(a, zf), nf, params.front_color});
        g.caps.push_back({to_vec3(b, zf), nf, params.front_color});
        g.caps.push_back({to_vec3(c, zf), nf, params.front_color});
    }
    for (size_t t = 0; t < tri_count; ++t) {
        const Vec2 a = shape.cap_vertices[shape.cap_indices[t * 3 + 0]] + offset;
        const Vec2 b = shape.cap_vertices[shape.cap_indices[t * 3 + 1]] + offset;
        const Vec2 c = shape.cap_vertices[shape.cap_indices[t * 3 + 2]] + offset;
        const Vec3 nb{0.0f, 0.0f, 1.0f};
        g.caps.push_back({to_vec3(a, zb), nb, params.back_color});
        g.caps.push_back({to_vec3(c, zb), nb, params.back_color});
        g.caps.push_back({to_vec3(b, zb), nb, params.back_color});
    }

    if (depth > 0.0f) {
        for (const auto& contour : shape.boundaries) add_walls(g.walls, contour, p, offset);
    }

    Bounds b = compute_bounds(g.caps);
    g.center = (b.min + b.max) * 0.5f;
    return g;
}

}  // namespace text3d
