#include "text3d/render_order.hpp"

#include <algorithm>
#include <cstddef>
#include <numeric>
#include <vector>

namespace text3d {

namespace {

std::size_t total_vertices(const TextMesh& mesh) {
    std::size_t n = 0;
    for (const auto& g : mesh.glyphs) n += g.walls.size() + g.caps.size();
    for (const auto& g : mesh.borders) n += g.walls.size() + g.caps.size();
    return n;
}

// 視点座標での奥行き (z) だけを求める
float view_depth(const Mat3& r, Vec3 p) { return r.m[2][0] * p.x + r.m[2][1] * p.y + r.m[2][2] * p.z; }

}  // namespace

TriangleList concat_triangles(const TextMesh& mesh) {
    TriangleList out;
    out.reserve(total_vertices(mesh));
    for (const auto& g : mesh.glyphs) {
        out.insert(out.end(), g.walls.begin(), g.walls.end());
        out.insert(out.end(), g.caps.begin(), g.caps.end());
    }
    for (const auto& g : mesh.borders) {
        out.insert(out.end(), g.walls.begin(), g.walls.end());
        out.insert(out.end(), g.caps.begin(), g.caps.end());
    }
    return out;
}

TriangleList painter_order(const TextMesh& mesh, const Mat3& view_rotation) {
    TriangleList out;
    out.reserve(total_vertices(mesh));

    std::vector<std::size_t> glyph_order(mesh.glyphs.size());
    std::iota(glyph_order.begin(), glyph_order.end(), std::size_t{0});
    std::vector<float> glyph_depth(mesh.glyphs.size());
    for (std::size_t i = 0; i < mesh.glyphs.size(); ++i) glyph_depth[i] = view_depth(view_rotation, mesh.glyphs[i].center);
    // 同じ奥行きなら元の順 (stable) にして、フレーム間でちらつかないようにする
    std::stable_sort(glyph_order.begin(), glyph_order.end(),
                     [&](std::size_t a, std::size_t b) { return glyph_depth[a] > glyph_depth[b]; });

    std::vector<std::size_t> tri_order;
    std::vector<float> tri_depth;
    for (const std::size_t gi : glyph_order) {
        const ExtrudedGlyph& g = mesh.glyphs[gi];
        const std::size_t tri_count = g.walls.size() / 3;
        tri_order.resize(tri_count);
        tri_depth.resize(tri_count);
        for (std::size_t t = 0; t < tri_count; ++t) {
            const Vec3 centroid = (g.walls[t * 3].pos + g.walls[t * 3 + 1].pos + g.walls[t * 3 + 2].pos) * (1.0f / 3.0f);
            tri_depth[t] = view_depth(view_rotation, centroid);
            tri_order[t] = t;
        }
        std::stable_sort(tri_order.begin(), tri_order.end(),
                         [&](std::size_t a, std::size_t b) { return tri_depth[a] > tri_depth[b]; });
        for (const std::size_t t : tri_order) {
            out.insert(out.end(), g.walls.begin() + static_cast<std::ptrdiff_t>(t * 3),
                       g.walls.begin() + static_cast<std::ptrdiff_t>(t * 3 + 3));
        }
        out.insert(out.end(), g.caps.begin(), g.caps.end());
    }
    return out;
}

}  // namespace text3d
