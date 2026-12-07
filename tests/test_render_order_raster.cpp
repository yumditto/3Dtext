// painter_order の妥当性を、ソフトウェアのラスタライズで確かめる:
// 「深度テストなし + 裏面カリング + painter_order の順に上書き」の結果が、
// 「深度バッファあり」(正解) の結果とほぼ一致するか (平行投影)
#include <doctest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <vector>

#include "test_helpers.hpp"
#include "text3d/math.hpp"
#include "text3d/render_order.hpp"
#include "text3d/text_mesh.hpp"

using namespace text3d;
using namespace text3d::test;

namespace {

// 凹んだ字形を含むテスト用の字形
class ShapeGlyphs : public GlyphSource {
public:
    FontMetrics metrics() override { return {80.0f, 20.0f, 0.0f}; }
    const GlyphData& glyph(char32_t c) override {
        auto it = cache_.find(c);
        if (it != cache_.end()) return it->second;
        GlyphData d;
        d.advance = 70.0f;
        if (c == U'L') {
            d.outline.contours = {{{0, -80}, {15, -80}, {15, -15}, {60, -15}, {60, 0}, {0, 0}}};
        } else if (c == U'O') {
            d.outline.contours = {square(0, -80, 60), reversed(square(15, -65, 30))};
        } else if (c == U'C') {
            d.outline.contours = {{{0, -80}, {60, -80}, {60, -65}, {15, -65}, {15, -15}, {60, -15}, {60, 0}, {0, 0}}};
        } else if (c == U'T') {
            d.outline.contours = {{{0, -80}, {60, -80}, {60, -65}, {37, -65}, {37, 0}, {23, 0}, {23, -65}, {0, -65}}};
        }
        return cache_.emplace(c, d).first->second;
    }

private:
    std::map<char32_t, GlyphData> cache_;
};

constexpr int kSize = 160;  // 画素数 (一辺)

struct Raster {
    std::vector<int> id = std::vector<int>(kSize * kSize, -1);
    std::vector<float> depth = std::vector<float>(kSize * kSize, std::numeric_limits<float>::infinity());
};

// 三角形 t (回転済み) を描く。use_depth = false なら後勝ち。裏面 (画面上で反時計回り) は描かない
void raster_triangle(Raster& r, const Vec3 (&p)[3], int id, bool use_depth, float scale) {
    auto sx = [&](Vec3 v) { return v.x * scale + kSize * 0.5f; };
    auto sy = [&](Vec3 v) { return v.y * scale + kSize * 0.5f; };
    const float x0 = sx(p[0]), y0 = sy(p[0]), x1 = sx(p[1]), y1 = sy(p[1]), x2 = sx(p[2]), y2 = sy(p[2]);
    const float area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    if (area <= 0.0f) return;  // カリング (規約: 表は画面上で時計回り = 正)
    const int minx = std::max(0, static_cast<int>(std::floor(std::min({x0, x1, x2}))));
    const int maxx = std::min(kSize - 1, static_cast<int>(std::ceil(std::max({x0, x1, x2}))));
    const int miny = std::max(0, static_cast<int>(std::floor(std::min({y0, y1, y2}))));
    const int maxy = std::min(kSize - 1, static_cast<int>(std::ceil(std::max({y0, y1, y2}))));
    for (int y = miny; y <= maxy; ++y) {
        for (int x = minx; x <= maxx; ++x) {
            const float px = static_cast<float>(x) + 0.5f, py = static_cast<float>(y) + 0.5f;
            const float w0 = (x2 - x1) * (py - y1) - (y2 - y1) * (px - x1);
            const float w1 = (x0 - x2) * (py - y2) - (y0 - y2) * (px - x2);
            const float w2 = (x1 - x0) * (py - y0) - (y1 - y0) * (px - x0);
            if (w0 < 0 || w1 < 0 || w2 < 0) continue;
            const float z = (w0 * p[0].z + w1 * p[1].z + w2 * p[2].z) / area;
            const auto k = static_cast<size_t>(y * kSize + x);
            if (use_depth && z >= r.depth[k]) continue;
            r.depth[k] = z;
            r.id[k] = id;
        }
    }
}

// 三角形の識別子: 同じ面 (法線がほぼ同じ & 同じ文字) なら同じ値になるようにする
int face_id(const MeshVertex* t, const TextMesh& mesh) {
    const Vec3 c = (t[0].pos + t[1].pos + t[2].pos) * (1.0f / 3.0f);
    int glyph = 0;
    float best = 1e9f;
    for (size_t g = 0; g < mesh.glyphs.size(); ++g) {
        const float d = std::abs(mesh.glyphs[g].center.x - c.x);
        if (d < best) {
            best = d;
            glyph = static_cast<int>(g);
        }
    }
    const Vec3 n = normalize(t[0].normal + t[1].normal + t[2].normal);
    const int nx = static_cast<int>(std::lround(n.x * 4)) + 4;
    const int ny = static_cast<int>(std::lround(n.y * 4)) + 4;
    const int nz = static_cast<int>(std::lround(n.z * 4)) + 4;
    return ((glyph * 9 + nx) * 9 + ny) * 9 + nz;
}

// depth_tolerance > 0 なら、違う面が見えていても奥行きの差がそれ以下の画素 (同じ辺を共有する細かい面の
// 境目) は一致とみなす。ベベルのように小さな面が多い形で、境目の画素の取り合いを誤りと数えないため
double mismatch_ratio(const TextMesh& mesh, const Mat3& rot, float scale, float depth_tolerance = 0.0f) {
    Raster truth, painter;
    const TriangleList all = concat_triangles(mesh);
    for (size_t i = 0; i < all.size(); i += 3) {
        const Vec3 p[3] = {rot * all[i].pos, rot * all[i + 1].pos, rot * all[i + 2].pos};
        raster_triangle(truth, p, face_id(&all[i], mesh), true, scale);
    }
    const TriangleList ordered = painter_order(mesh, rot);
    for (size_t i = 0; i < ordered.size(); i += 3) {
        const Vec3 p[3] = {rot * ordered[i].pos, rot * ordered[i + 1].pos, rot * ordered[i + 2].pos};
        raster_triangle(painter, p, face_id(&ordered[i], mesh), false, scale);
    }
    int covered = 0, diff = 0;
    for (size_t k = 0; k < truth.id.size(); ++k) {
        if (truth.id[k] < 0 && painter.id[k] < 0) continue;
        ++covered;
        if (truth.id[k] == painter.id[k]) continue;
        if (depth_tolerance > 0.0f && truth.id[k] >= 0 && painter.id[k] >= 0 &&
            painter.depth[k] <= truth.depth[k] + depth_tolerance) {
            continue;
        }
        ++diff;
    }
    return covered ? static_cast<double>(diff) / covered : 0.0;
}

}  // namespace

TEST_CASE("painter_order: 深度バッファありの描画とほぼ一致する (凹んだ字形・各種回転)") {
    ShapeGlyphs src;
    TextMeshParams p;
    p.extrude.depth = 120.0f;         // 深い押し出し = 側面どうしの重なりが多い
    p.layout.letter_spacing = -5.0f;  // 文字を詰める
    const TextMesh mesh = build_text_mesh(U"LOCT", src, p);
    REQUIRE(mesh.glyphs.size() == 4);
    const float scale = 0.5f;  // 幅 280px → 140 画素

    const float angles[][3] = {{0, 0, 0},   {0, 30, 0},  {0, 60, 0},   {0, -45, 0}, {30, 0, 0},
                               {-40, 0, 0}, {25, 35, 0}, {-30, 50, 20}, {0, 150, 0}, {60, -30, 10},
                               {0, 80, 0},  {70, 0, 0},  {-60, -60, 0}, {45, 45, 45}, {10, -75, -10}};
    for (const auto& a : angles) {
        const Mat3 rot = rotation_xyz(a[0], a[1], a[2]);
        const double ratio = mismatch_ratio(mesh, rot, scale);
        INFO("rx=" << a[0] << " ry=" << a[1] << " rz=" << a[2] << " mismatch=" << ratio);
        // 面の境目の画素 (どちらの面とも言える) だけの差に収まること
        CHECK(ratio < 0.02);
    }
}

TEST_CASE("painter_order: ベベル付きでも深度バッファありの描画とほぼ一致する") {
    // ベベルは側面と同じく「奥→手前に並べる面」に入る。前面・背面のキャップは同じ文字のどの面より
    // 手前 (奥) の平面にあるので、最後に描く規則はそのまま成り立つ
    ShapeGlyphs src;
    TextMeshParams p;
    p.extrude.depth = 60.0f;
    p.extrude.bevel = {BevelSides::Both, BevelProfile::Round, 5.0f, 8.0f, 4};
    p.layout.letter_spacing = -5.0f;
    const TextMesh mesh = build_text_mesh(U"LOCT", src, p);
    REQUIRE(mesh.glyphs.size() == 4);
    const float angles[][3] = {{0, 0, 0},  {0, 30, 0},    {0, 60, 0},  {30, 0, 0},   {25, 35, 0},
                               {-30, 50, 20}, {0, 150, 0}, {60, -30, 10}, {45, 45, 45}, {10, -75, -10}};
    for (const auto& a : angles) {
        // 奥行きの差が 1px 以下の取り違えは見た目に出ない
        const double ratio = mismatch_ratio(mesh, rotation_xyz(a[0], a[1], a[2]), 0.5f, 1.0f);
        INFO("rx=" << a[0] << " ry=" << a[1] << " rz=" << a[2] << " mismatch=" << ratio);
        CHECK(ratio < 0.02);
    }
}

TEST_CASE("painter_order の検査が誤りを検出できること (逆順に描くと一致しない)") {
    ShapeGlyphs src;
    TextMeshParams p;
    p.extrude.depth = 120.0f;
    const TextMesh mesh = build_text_mesh(U"LOCT", src, p);
    const Mat3 rot = rotation_xyz(25, 35, 0);
    Raster truth, reversed_order;
    const TriangleList all = concat_triangles(mesh);
    for (size_t i = 0; i < all.size(); i += 3) {
        const Vec3 q[3] = {rot * all[i].pos, rot * all[i + 1].pos, rot * all[i + 2].pos};
        raster_triangle(truth, q, face_id(&all[i], mesh), true, 0.5f);
    }
    const TriangleList ordered = painter_order(mesh, rot);
    for (size_t i = ordered.size(); i >= 3; i -= 3) {
        const Vec3 q[3] = {rot * ordered[i - 3].pos, rot * ordered[i - 2].pos, rot * ordered[i - 1].pos};
        raster_triangle(reversed_order, q, face_id(&ordered[i - 3], mesh), false, 0.5f);
    }
    int diff = 0;
    for (size_t k = 0; k < truth.id.size(); ++k) diff += truth.id[k] != reversed_order.id[k] ? 1 : 0;
    CHECK(diff > 100);
}
