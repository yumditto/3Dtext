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

#include "text3d/parallel.hpp"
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

bool same_contours(const std::vector<Contour>& a, const std::vector<Contour>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        const Contour& ca = a[i];
        const Contour& cb = b[i];
        if (ca.size() != cb.size()) return false;
        for (size_t k = 0; k < ca.size(); ++k) {
            if (ca[k].x != cb[k].x || ca[k].y != cb[k].y) return false;
        }
    }
    return true;
}

namespace {

// 縁の 2D (外形・三角形分割・ベベルの 2D) を決める値が同じか (ベベルの深さ・厚み・奥ずらしは 3D 側)
bool same_layer_2d(const BorderLayerParams& a, const BorderLayerParams& b) {
    return a.width == b.width && a.join == b.join && a.bevel.sides == b.bevel.sides &&
           a.bevel.profile == b.bevel.profile && a.bevel.width == b.bevel.width && a.bevel.segments == b.bevel.segments;
}

bool same_layer_3d(const BorderLayerParams& a, const BorderLayerParams& b) {
    return same_layer_2d(a, b) && a.thickness == b.thickness && a.step_back == b.step_back &&
           a.bevel.depth == b.bevel.depth;
}

bool same_z(const ExtrudeZ& a, const ExtrudeZ& b) {
    return a.front == b.front && a.back == b.back && a.side_front == b.side_front && a.side_back == b.side_back &&
           a.bevel_depth == b.bevel_depth && a.front_bevel == b.front_bevel && a.back_bevel == b.back_bevel;
}

ExtrudeParams layer_extrude_params(const BorderLayerParams& lp, float base_depth, float smooth_angle_deg) {
    ExtrudeParams ep;
    ep.depth = (std::isfinite(lp.thickness) && lp.thickness > 0.0f) ? lp.thickness : base_depth;
    ep.smooth_angle_deg = smooth_angle_deg;
    ep.bevel = lp.bevel;
    return ep;
}

// 縁の z の範囲: 前面を内側の前面から「奥ずらし」だけ奥へ置いたもの
ExtrudeZ placed_layer_z(const BorderLayerParams& lp, const ExtrudeParams& ep, const BevelShape& bevel,
                        const ExtrudeZ& inner_z) {
    ExtrudeZ z = extrude_z_range(ep, bevel_usable(bevel, ep));
    const float step = std::isfinite(lp.step_back) ? std::max(lp.step_back, 0.0f) : 0.0f;
    shift_z(z, inner_z.front + step - z.front);
    return z;
}

// 縁の 3D: 押し出して奥ずらしの位置へ置き、内側に隠れる前面・背面を見える輪にする
BorderLayerMesh build_layer_3d(int layer_number, const BorderLayerParams& lp, const ExtrudeParams& ep,
                               const std::vector<Contour>& footprint, const FlatShape& shape, const BevelShape& bevel,
                               const std::vector<Contour>& inner, const ExtrudeZ& inner_z, float smooth_angle_deg) {
    BorderLayerMesh layer;
    layer.layer = layer_number;
    layer.footprint = footprint;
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
            append_groove_walls(layer.mesh.walls, inner, smooth_angle_deg, z_top, std::min(inner_z.side_front, z_bottom));
        }
        if (back_ring) {
            append_ring_cap(caps, z.back_bevel ? bevel.face.boundaries : shape.boundaries, inner, z.back, false);
            append_groove_walls(layer.mesh.walls, inner, smooth_angle_deg, std::max(inner_z.side_back, z_top), z_bottom);
        }
        layer.mesh.caps = std::move(caps);
    }
    finish_glyph(layer.mesh, layer.layer);
    return layer;
}

}  // namespace

std::vector<BorderLayerMesh> build_borders(const BorderBase& base, const BorderParams& params, BorderBuildCache* cache) {
    std::vector<BorderLayerMesh> out;
    BorderBuildCache local;
    BorderBuildCache& c = cache ? *cache : local;
    c.rebuilt_2d = 0;
    c.rebuilt_3d = 0;
    if (params.layers.empty()) return out;

    // 文字の外形を合わせたもの (土台が同じなら前回のもの)
    if (!c.has_base || !same_contours(c.base_boundaries, base.boundaries)) {
        c.base_boundaries = base.boundaries;
        c.merged = offset_region(base.boundaries, 0.0f, BorderJoin::Round);
        c.has_base = true;
    }
    if (c.merged.empty()) return out;
    const std::vector<Contour>* inner = &c.merged;
    ExtrudeZ inner_z = base.z;
    const float base_depth = std::max(base.z.back - base.z.front, 0.0f);

    const int count = std::min<int>(static_cast<int>(params.layers.size()), kMaxBorderLayers);
    if (c.layers.size() < static_cast<size_t>(kMaxBorderLayers)) c.layers.resize(kMaxBorderLayers);

    // 1. 外形は内側から順に決まる (広げるのは軽い)。変わった縁は 2D を作り直す印を付ける
    std::vector<int> active;       // 使う縁 (太さのある縁) の番号 - 1
    std::vector<int> needs_2d;     // 2D (三角形分割・ベベル) を作り直す縁
    std::vector<char> hit(static_cast<size_t>(kMaxBorderLayers), 0);
    for (int i = 0; i < count; ++i) {
        const BorderLayerParams& lp = params.layers[static_cast<size_t>(i)];
        BorderBuildCache::Layer& e = c.layers[static_cast<size_t>(i)];
        if (!(lp.width >= kMinBorderWidth)) continue;  // NaN もここで飛ばす

        // 内側の外形・太さ・角・ベベルの 2D が同じなら前回のもの
        const bool hit_2d = e.has_2d && same_layer_2d(e.params, lp) && e.smooth_angle_deg == params.smooth_angle_deg &&
                            same_contours(e.inner, *inner);
        hit[static_cast<size_t>(i)] = static_cast<char>(hit_2d);
        if (!hit_2d) {
            ++c.rebuilt_2d;
            e = {};
            e.has_2d = true;
            e.inner = *inner;
            e.params = lp;
            e.smooth_angle_deg = params.smooth_angle_deg;
            e.footprint = offset_region(*inner, lp.width, lp.join);
            if (!e.footprint.empty()) {
                Outline outline;
                outline.contours = e.footprint;
                outline.fill_rule = FillRule::NonZero;
                e.shape = tessellate(outline);
                if (!e.shape.empty()) needs_2d.push_back(i);
            }
        }
        // 縁が作れない・三角形分割できない縁は飛ばす (次の縁の土台は内側の外形のまま)
        if (e.footprint.empty() || e.shape.empty()) continue;
        active.push_back(i);
        inner = &e.footprint;
    }

    // 2. 縁ごとのベベルの 2D は互いに独立 (重い)。コアに分けて作る
    parallel_for(needs_2d.size(), [&](size_t k) {
        const int i = needs_2d[k];
        BorderBuildCache::Layer& e = c.layers[static_cast<size_t>(i)];
        e.bevel = prepare_bevel(e.shape, layer_extrude_params(params.layers[static_cast<size_t>(i)], base_depth,
                                                              params.smooth_angle_deg));
    });

    // 3. 3D: 縁の z は内側の z から順に決まる (軽い)。2D に加えて厚み・奥ずらし・ベベルの深さ・土台の奥行き・
    //    内側の z が同じなら前回のもの。作り直す縁 (押し出し・見える輪・溝の壁) は互いに独立なのでコアに分ける
    std::vector<int> needs_3d;
    for (const int i : active) {
        const BorderLayerParams& lp = params.layers[static_cast<size_t>(i)];
        BorderBuildCache::Layer& e = c.layers[static_cast<size_t>(i)];
        const bool hit_3d = hit[static_cast<size_t>(i)] && e.has_3d && same_layer_3d(e.params, lp) &&
                            e.base_depth == base_depth && same_z(e.inner_z, inner_z);
        const ExtrudeParams ep = layer_extrude_params(lp, base_depth, params.smooth_angle_deg);
        if (!hit_3d) {
            e.params = lp;
            e.base_depth = base_depth;
            e.inner_z = inner_z;
            e.has_3d = false;
            needs_3d.push_back(i);
        }
        inner_z = placed_layer_z(lp, ep, e.bevel, inner_z);
    }
    c.rebuilt_3d = static_cast<int>(needs_3d.size());
    parallel_for(needs_3d.size(), [&](size_t k) {
        const int i = needs_3d[k];
        const BorderLayerParams& lp = params.layers[static_cast<size_t>(i)];
        BorderBuildCache::Layer& e = c.layers[static_cast<size_t>(i)];
        e.result = build_layer_3d(i + 1, lp, layer_extrude_params(lp, base_depth, params.smooth_angle_deg), e.footprint,
                                  e.shape, e.bevel, e.inner, e.inner_z, params.smooth_angle_deg);
        e.has_3d = true;
    });
    out.reserve(active.size());
    for (const int i : active) out.push_back(c.layers[static_cast<size_t>(i)].result);
    return out;
}

}  // namespace text3d
