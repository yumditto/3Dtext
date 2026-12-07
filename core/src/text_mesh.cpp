#include "text3d/text_mesh.hpp"

#include <algorithm>
#include <unordered_map>

#include "text3d/tessellate.hpp"

namespace text3d {

TextMesh build_text_mesh(std::u32string_view text, GlyphSource& source, const TextMeshParams& params) {
    TextMesh mesh;
    const FontMetrics metrics = source.metrics();
    mesh.layout = layout_text(text, metrics, params.layout, [&](char32_t c) { return source.glyph(c).advance; });

    // 同じ文字の三角形分割は1回だけ行う
    std::unordered_map<char32_t, FlatShape> shapes;
    bool has_bounds = false;
    for (const auto& placed : mesh.layout.glyphs) {
        auto it = shapes.find(placed.code_point);
        if (it == shapes.end()) {
            const GlyphData& data = source.glyph(placed.code_point);
            FlatShape shape = tessellate(data.outline);
            if (shape.empty() && !data.outline.empty()) ++mesh.failed_glyphs;
            it = shapes.emplace(placed.code_point, std::move(shape)).first;
        }
        if (it->second.empty()) continue;
        ExtrudedGlyph g = extrude(it->second, params.extrude, placed.origin);
        if (g.empty()) continue;
        mesh.triangle_count += (g.walls.size() + g.caps.size()) / 3;
        const Bounds gb = compute_bounds(g.caps);
        const Bounds wb = g.walls.empty() ? gb : compute_bounds(g.walls);
        const Vec3 lo{std::min(gb.min.x, wb.min.x), std::min(gb.min.y, wb.min.y), std::min(gb.min.z, wb.min.z)};
        const Vec3 hi{std::max(gb.max.x, wb.max.x), std::max(gb.max.y, wb.max.y), std::max(gb.max.z, wb.max.z)};
        if (!has_bounds) {
            mesh.bounds = {lo, hi};
            has_bounds = true;
        } else {
            mesh.bounds.min = {std::min(mesh.bounds.min.x, lo.x), std::min(mesh.bounds.min.y, lo.y),
                               std::min(mesh.bounds.min.z, lo.z)};
            mesh.bounds.max = {std::max(mesh.bounds.max.x, hi.x), std::max(mesh.bounds.max.y, hi.y),
                               std::max(mesh.bounds.max.z, hi.z)};
        }
        mesh.glyphs.push_back(std::move(g));
    }
    return mesh;
}

}  // namespace text3d
