#include "text3d/border.hpp"

// Clipper2 のヘッダは MSVC の /W4 で C4702 (到達しないコード) を出す (bevel.cpp と同じ対処)
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4702)
#endif
#include <clipper2/clipper.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <algorithm>
#include <cmath>

#include "text3d/tessellate.hpp"

namespace text3d {

namespace {

// Clipper2 の座標の精度 (小数点以下の桁数)。bevel.cpp と同じ 0.001px 単位
constexpr int kClipperPrecision = 3;
// 丸い角を折れ線にするときの最大のずれ (px)。字形の曲線の許容誤差 (0.25px) より細かくする
constexpr double kArcTolerance = 0.05;
// とがった角を伸ばす上限 (広げる量の何倍まで)。これより鋭い角は平らに切る
constexpr double kMiterLimit = 3.0;

Clipper2Lib::PathsD to_paths(const std::vector<Contour>& region) {
    Clipper2Lib::PathsD paths;
    paths.reserve(region.size());
    for (const auto& c : region) {
        if (c.size() < 3) continue;
        Clipper2Lib::PathD p;
        p.reserve(c.size());
        bool ok = true;
        for (const auto& v : c) {
            ok = ok && std::isfinite(v.x) && std::isfinite(v.y);
            p.emplace_back(v.x, v.y);
        }
        if (ok) paths.push_back(std::move(p));
    }
    return paths;
}

std::vector<Contour> to_contours(const Clipper2Lib::PathsD& paths) {
    std::vector<Contour> out;
    out.reserve(paths.size());
    for (const auto& p : paths) {
        if (p.size() < 3) continue;
        Contour c;
        c.reserve(p.size());
        for (const auto& v : p) c.push_back({static_cast<float>(v.x), static_cast<float>(v.y)});
        out.push_back(std::move(c));
    }
    return out;
}

Clipper2Lib::JoinType to_join(BorderJoin join) {
    switch (join) {
        case BorderJoin::Miter: return Clipper2Lib::JoinType::Miter;
        case BorderJoin::Square: return Clipper2Lib::JoinType::Square;
        case BorderJoin::Round: break;
    }
    return Clipper2Lib::JoinType::Round;
}

void shift_z(ExtrudeZ& z, float dz) {
    z.front += dz;
    z.back += dz;
    z.side_front += dz;
    z.side_back += dz;
}

void shift_z(TriangleList& tris, float dz) {
    for (auto& v : tris) v.pos.z += dz;
}

// ベベルの断面で、輪郭から inset だけ内側の点の rise (側面の端から前面へ向かう高さ)
float rise_at(const std::vector<BevelProfilePoint>& profile, float inset) {
    if (profile.empty()) return 0.0f;
    if (inset <= profile.front().inset) return profile.front().rise;
    for (size_t i = 1; i < profile.size(); ++i) {
        const BevelProfilePoint& a = profile[i - 1];
        const BevelProfilePoint& b = profile[i];
        if (inset <= b.inset) {
            const float span = b.inset - a.inset;
            const float t = span > 0.0f ? (inset - a.inset) / span : 1.0f;
            return a.rise + (b.rise - a.rise) * t;
        }
    }
    return profile.back().rise;
}

// 平面の輪 (face - inner) をキャップとして足す
void append_ring_cap(TriangleList& out, const std::vector<Contour>& face, const std::vector<Contour>& inner, float z,
                     bool front) {
    const std::vector<Contour> ring = subtract_region(face, inner);
    if (ring.empty()) return;
    Outline o;
    o.contours = ring;
    o.fill_rule = FillRule::NonZero;
    append_cap(out, tessellate(o), z, front);
}

// 内側の外形に沿って、内側を向いた壁 (溝の壁) を足す
void append_groove_walls(TriangleList& out, const std::vector<Contour>& inner, float smooth_angle_deg, float zf,
                         float zb) {
    if (!(zb > zf)) return;
    for (const auto& c : inner) {
        Contour reversed(c.rbegin(), c.rend());
        append_side_walls(out, reversed, smooth_angle_deg, zf, zb);
    }
}

void finish_glyph(ExtrudedGlyph& g, int layer) {
    const auto tag = [layer](TriangleList& tris) {
        for (auto& v : tris) v.face.layer = static_cast<std::uint8_t>(layer);
    };
    tag(g.walls);
    tag(g.caps);
    if (g.empty()) {
        g.center = {};
        return;
    }
    const Bounds b = compute_bounds(g.caps.empty() ? g.walls : g.caps);
    g.center = (b.min + b.max) * 0.5f;
}

}  // namespace

std::vector<Contour> offset_region(const std::vector<Contour>& region, float distance, BorderJoin join) {
    const Clipper2Lib::PathsD paths = to_paths(region);
    if (paths.empty()) return {};
    // 重なりを合わせて向きをそろえてから広げる (InflatePaths は向きのそろった入力を前提とする)
    Clipper2Lib::PathsD merged = Clipper2Lib::Union(paths, Clipper2Lib::FillRule::NonZero, kClipperPrecision);
    if (std::isfinite(distance) && distance != 0.0f && !merged.empty()) {
        merged = Clipper2Lib::InflatePaths(merged, distance, to_join(join), Clipper2Lib::EndType::Polygon, kMiterLimit,
                                           kClipperPrecision, kArcTolerance);
        // 結果の向きを規約 (外周が正) にそろえる
        merged = Clipper2Lib::Union(merged, Clipper2Lib::FillRule::NonZero, kClipperPrecision);
    }
    return to_contours(merged);
}

std::vector<Contour> subtract_region(const std::vector<Contour>& a, const std::vector<Contour>& b) {
    const Clipper2Lib::PathsD pa = to_paths(a);
    if (pa.empty()) return {};
    const Clipper2Lib::PathsD pb = to_paths(b);
    if (pb.empty()) return to_contours(Clipper2Lib::Union(pa, Clipper2Lib::FillRule::NonZero, kClipperPrecision));
    return to_contours(Clipper2Lib::Difference(pa, pb, Clipper2Lib::FillRule::NonZero, kClipperPrecision));
}

std::vector<BorderLayerMesh> build_borders(const BorderBase& base, const BorderParams& params) {
    std::vector<BorderLayerMesh> out;
    if (params.layers.empty()) return out;

    std::vector<Contour> inner = offset_region(base.boundaries, 0.0f, BorderJoin::Round);
    if (inner.empty()) return out;
    ExtrudeZ inner_z = base.z;
    const float base_depth = std::max(base.z.back - base.z.front, 0.0f);

    const int count = std::min<int>(static_cast<int>(params.layers.size()), kMaxBorderLayers);
    for (int i = 0; i < count; ++i) {
        const BorderLayerParams& lp = params.layers[static_cast<size_t>(i)];
        if (!(lp.width >= kMinBorderWidth)) continue;  // NaN もここで飛ばす

        BorderLayerMesh layer;
        layer.layer = i + 1;
        layer.footprint = offset_region(inner, lp.width, lp.join);
        if (layer.footprint.empty()) continue;
        Outline outline;
        outline.contours = layer.footprint;
        outline.fill_rule = FillRule::NonZero;
        const FlatShape shape = tessellate(outline);
        if (shape.empty()) continue;

        ExtrudeParams ep;
        ep.depth = (std::isfinite(lp.thickness) && lp.thickness > 0.0f) ? lp.thickness : base_depth;
        ep.smooth_angle_deg = params.smooth_angle_deg;
        ep.bevel = lp.bevel;
        const BevelShape bevel = prepare_bevel(shape, ep);
        layer.mesh = extrude(shape, bevel, ep);
        layer.z = extrude_z_range(ep, bevel_usable(bevel, ep));

        // 前面を内側の前面から「奥ずらし」だけ奥へ置く
        const float step = std::isfinite(lp.step_back) ? std::max(lp.step_back, 0.0f) : 0.0f;
        const float dz = inner_z.front + step - layer.z.front;
        shift_z(layer.z, dz);
        shift_z(layer.mesh.walls, dz);
        shift_z(layer.mesh.caps, dz);
        const ExtrudeZ& z = layer.z;

        // 前面・背面が内側の立体の中にあるなら、内側に隠れる部分を除いた輪だけにする
        const bool front_ring = z.front >= inner_z.front && z.front <= inner_z.back;
        const bool back_ring = z.back >= inner_z.front && z.back <= inner_z.back;
        if (front_ring || back_ring) {
            TriangleList caps;
            caps.reserve(layer.mesh.caps.size());
            for (const auto& v : layer.mesh.caps) {
                const bool is_front = v.face.group == FaceGroup::Front;
                if ((is_front && !front_ring) || (!is_front && !back_ring)) caps.push_back(v);
            }
            const auto profile =
                z.front_bevel ? sample_bevel_profile(lp.bevel.profile, std::clamp(lp.bevel.segments, 1, kMaxBevelSegments),
                                                     lp.bevel.width, z.bevel_depth)
                              : std::vector<BevelProfilePoint>{};
            // 内側の外形の位置でのこの縁の表面の z (ベベルが縁の太さより広いと、前面より奥になる)
            const float z_top = z.front_bevel ? z.side_front - rise_at(profile, lp.width) : z.front;
            const float z_bottom = z.back_bevel ? z.side_back + rise_at(profile, lp.width) : z.back;
            if (front_ring) {
                append_ring_cap(caps, z.front_bevel ? bevel.face.boundaries : shape.boundaries, inner, z.front, true);
                // 内側のベベルで削れたところを、内側を向いた壁でふさぐ
                append_groove_walls(layer.mesh.walls, inner, params.smooth_angle_deg, z_top,
                                    std::min(inner_z.side_front, z_bottom));
            }
            if (back_ring) {
                append_ring_cap(caps, z.back_bevel ? bevel.face.boundaries : shape.boundaries, inner, z.back, false);
                append_groove_walls(layer.mesh.walls, inner, params.smooth_angle_deg,
                                    std::max(inner_z.side_back, z_top), z_bottom);
            }
            layer.mesh.caps = std::move(caps);
        }
        finish_glyph(layer.mesh, layer.layer);

        inner = layer.footprint;
        inner_z = layer.z;
        out.push_back(std::move(layer));
    }
    return out;
}

}  // namespace text3d
