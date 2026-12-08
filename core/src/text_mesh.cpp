#include "text3d/text_mesh.hpp"

#include <algorithm>
#include <array>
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
        bool borders_ready = false;
        std::vector<ExtrudedGlyph> borders;  // 文字ごとの縁取り (原点の位置。borders_per_glyph のとき)
    };
    const bool per_glyph_borders = params.borders_per_glyph && !params.borders.layers.empty();
    const bool text_bevel = params.extrude.bevel.sides != BevelSides::None && params.extrude.bevel.width > 0.0f;
    const ExtrudeZ text_z = extrude_z_range(params.extrude, text_bevel);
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
        g.text_index = placed.text_index;
        if (per_glyph_borders) {
            Prepared& pr = it->second;
            if (!pr.borders_ready) {
                pr.borders_ready = true;
                BorderBase base;
                base.boundaries = pr.shape.boundaries;
                base.z = text_z;
                for (auto& layer : build_borders(base, params.borders)) pr.borders.push_back(std::move(layer.mesh));
            }
            const Vec3 shift{placed.origin.x, placed.origin.y, (mesh.glyphs.size() % 2 == 1) ? kGlyphBorderParityGap : 0.0f};
            for (const auto& b : pr.borders) {
                TriangleList walls = b.walls;
                TriangleList caps = b.caps;
                translate(walls, shift);
                translate(caps, shift);
                g.walls.insert(g.walls.end(), walls.begin(), walls.end());
                g.caps.insert(g.caps.end(), caps.begin(), caps.end());
            }
        }
        mesh.triangle_count += (g.walls.size() + g.caps.size()) / 3;
        add_bounds(g);
        if (want_borders && !per_glyph_borders) {
            for (const auto& c : it->second.shape.boundaries) {
                Contour moved;
                moved.reserve(c.size());
                for (const auto& p : c) moved.push_back(p + placed.origin);
                border_base.boundaries.push_back(std::move(moved));
            }
        }
        mesh.glyphs.push_back(std::move(g));
    }

    if (want_borders && !per_glyph_borders && !border_base.boundaries.empty()) {
        // 文字の z の範囲は extrude() と同じ規則。ベベルの 2D が作れなかった文字があっても、指定どおりとみなす
        border_base.z = text_z;
        for (auto& layer : build_borders(border_base, params.borders)) {
            if (layer.mesh.empty()) continue;
            mesh.triangle_count += (layer.mesh.walls.size() + layer.mesh.caps.size()) / 3;
            add_bounds(layer.mesh);
            mesh.borders.push_back(std::move(layer.mesh));
        }
    }
    stamp_rest_positions(mesh);
    return mesh;
}

void stamp_rest_positions(TextMesh& mesh) {
    // 文字ごとの外接矩形 (文字そのもの = layer 0 の頂点。文字ごとの縁取りは含めない)
    bool any = false;
    Vec3 all_lo{}, all_hi{};
    std::vector<std::array<float, 4>> boxes(mesh.glyphs.size());
    for (std::size_t i = 0; i < mesh.glyphs.size(); ++i) {
        const ExtrudedGlyph& g = mesh.glyphs[i];
        bool found = false;
        std::array<float, 4> b{};
        Vec3 zlo{}, zhi{};
        for (const TriangleList* list : {&g.caps, &g.walls}) {
            for (const MeshVertex& v : *list) {
                if (v.face.layer != 0) continue;
                if (!found) {
                    b = {v.pos.x, v.pos.y, v.pos.x, v.pos.y};
                    zlo = zhi = v.pos;
                    found = true;
                }
                b[0] = std::min(b[0], v.pos.x);
                b[1] = std::min(b[1], v.pos.y);
                b[2] = std::max(b[2], v.pos.x);
                b[3] = std::max(b[3], v.pos.y);
                zlo.z = std::min(zlo.z, v.pos.z);
                zhi.z = std::max(zhi.z, v.pos.z);
            }
        }
        boxes[i] = b;
        if (!found) continue;
        if (!any) {
            all_lo = {b[0], b[1], zlo.z};
            all_hi = {b[2], b[3], zhi.z};
            any = true;
        } else {
            all_lo = {std::min(all_lo.x, b[0]), std::min(all_lo.y, b[1]), std::min(all_lo.z, zlo.z)};
            all_hi = {std::max(all_hi.x, b[2]), std::max(all_hi.y, b[3]), std::max(all_hi.z, zhi.z)};
        }
    }
    mesh.letters_bounds = any ? Bounds{all_lo, all_hi} : Bounds{};
    const std::array<float, 4> whole{all_lo.x, all_lo.y, all_hi.x, all_hi.y};
    const auto stamp = [](TriangleList& list, const std::array<float, 4>& own, const std::array<float, 4>& border_box) {
        for (MeshVertex& v : list) {
            v.rest = v.pos;
            const std::array<float, 4>& b = v.face.layer == 0 ? own : border_box;
            v.glyph_lo_x = b[0];
            v.glyph_lo_y = b[1];
            v.glyph_hi_x = b[2];
            v.glyph_hi_y = b[3];
        }
    };
    for (std::size_t i = 0; i < mesh.glyphs.size(); ++i) {
        stamp(mesh.glyphs[i].caps, boxes[i], whole);
        stamp(mesh.glyphs[i].walls, boxes[i], whole);
    }
    for (ExtrudedGlyph& b : mesh.borders) {
        stamp(b.caps, whole, whole);
        stamp(b.walls, whole, whole);
    }
}

}  // namespace text3d
