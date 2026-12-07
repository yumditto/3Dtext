#include "text3d/text_mesh.hpp"

#include <algorithm>
#include <unordered_map>

#include "text3d/tessellate.hpp"

namespace text3d {

TextMesh build_text_mesh(std::u32string_view text, GlyphSource& source, const TextMeshParams& params) {
    TextMesh mesh;
    const FontMetrics metrics = source.metrics();
    mesh.layout = layout_text(text, metrics, params.layout, [&](char32_t c) { return source.glyph(c).advance; });

    // 同じ文字の三角形分割・ベベルの輪郭づくりは1回だけ行う
    struct Prepared {
        FlatShape shape;
        BevelShape bevel;
    };
    std::unordered_map<char32_t, Prepared> shapes;
    bool has_bounds = false;
    const auto add_bounds = [&](const ExtrudedGlyph& g) {
        const Bounds gb = compute_bounds(g.caps.empty() ? g.walls : g.caps);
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
    };
    // 縁取りの土台: 並べた位置での全文字の境界輪郭
    const bool want_borders = !params.borders.layers.empty();
    BorderBase border_base;
    for (const auto& placed : mesh.layout.glyphs) {
        auto it = shapes.find(placed.code_point);
        if (it == shapes.end()) {
            const GlyphData& data = source.glyph(placed.code_point);
            Prepared prepared;
            prepared.shape = tessellate(data.outline);
            if (prepared.shape.empty() && !data.outline.empty()) ++mesh.failed_glyphs;
            prepared.bevel = prepare_bevel(prepared.shape, params.extrude);
            it = shapes.emplace(placed.code_point, std::move(prepared)).first;
        }
        if (it->second.shape.empty()) continue;
        ExtrudedGlyph g = extrude(it->second.shape, it->second.bevel, params.extrude, placed.origin);
        if (g.empty()) continue;
        mesh.triangle_count += (g.walls.size() + g.caps.size()) / 3;
        add_bounds(g);
        if (want_borders) {
            for (const auto& c : it->second.shape.boundaries) {
                Contour moved;
                moved.reserve(c.size());
                for (const auto& p : c) moved.push_back(p + placed.origin);
                border_base.boundaries.push_back(std::move(moved));
            }
        }
        mesh.glyphs.push_back(std::move(g));
    }

    if (want_borders && !border_base.boundaries.empty()) {
        // 文字の z の範囲は extrude() と同じ規則。ベベルの 2D が作れなかった文字があっても、指定どおりとみなす
        const bool text_bevel = params.extrude.bevel.sides != BevelSides::None && params.extrude.bevel.width > 0.0f;
        border_base.z = extrude_z_range(params.extrude, text_bevel);
        for (auto& layer : build_borders(border_base, params.borders)) {
            if (layer.mesh.empty()) continue;
            mesh.triangle_count += (layer.mesh.walls.size() + layer.mesh.caps.size()) / 3;
            add_bounds(layer.mesh);
            mesh.borders.push_back(std::move(layer.mesh));
        }
    }
    return mesh;
}

}  // namespace text3d
