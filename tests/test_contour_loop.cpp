#include <doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "test_helpers.hpp"
#include "text3d/contour_loop.hpp"
#include "text3d/extrude.hpp"
#include "text3d/shine.hpp"

using namespace text3d;
using namespace text3d::test;

namespace {

FlatShape shape_of(std::vector<Contour> contours) {
    Outline o;
    o.contours = std::move(contours);
    return tessellate(o);
}

// 三角形の 3 頂点の位置の差 (継ぎ目をまたがない値になっているか)
float loop_span(const MeshVertex& a, const MeshVertex& b, const MeshVertex& c) {
    return std::max({a.contour_loop, b.contour_loop, c.contour_loop}) -
           std::min({a.contour_loop, b.contour_loop, c.contour_loop});
}

}  // namespace

TEST_CASE("contour_loop_positions: 一番上の左から時計回りに周の長さで割る") {
    // 正方形 (0,0)-(10,10)。外側の輪郭 (時計回り) の並びを 1 つずらして始める
    Contour sq = square(0, 0, 10);
    REQUIRE(signed_area(sq) > 0.0f);
    Contour rotated(sq.begin() + 2, sq.end());
    rotated.insert(rotated.end(), sq.begin(), sq.begin() + 2);
    const auto u = contour_loop_positions(rotated);
    REQUIRE(u.size() == 4);
    for (size_t i = 0; i < 4; ++i) {
        const Vec2 p = rotated[i];
        // 画面 (y 下) で時計回り: 左上 0 → 右上 0.25 → 右下 0.5 → 左下 0.75
        const float expected = p.x == 0 && p.y == 0 ? 0.0f : p.x == 10 && p.y == 0 ? 0.25f : p.x == 10 ? 0.5f : 0.75f;
        CAPTURE(p.x);
        CAPTURE(p.y);
        CHECK(u[i] == doctest::Approx(expected));
    }
    // 穴 (逆向きの並び) も画面上で時計回りに数える
    const Contour hole = reversed(square(0, 0, 10));
    const auto uh = contour_loop_positions(hole);
    for (size_t i = 0; i < 4; ++i) {
        const Vec2 p = hole[i];
        if (p.x == 10 && p.y == 0) CHECK(uh[i] == doctest::Approx(0.25f));
        if (p.x == 0 && p.y == 10) CHECK(uh[i] == doctest::Approx(0.75f));
    }
    CHECK(contour_loop_positions(Contour{{0, 0}, {1, 1}}) == std::vector<float>{0.0f, 0.0f});
}

TEST_CASE("loop_unwrap と ContourLoopMap") {
    CHECK(loop_unwrap(0.95f, 0.02f) == doctest::Approx(1.02f));
    CHECK(loop_unwrap(0.02f, 0.95f) == doctest::Approx(-0.05f));
    CHECK(loop_unwrap(0.3f, 0.5f) == doctest::Approx(0.5f));
    const ContourLoopMap map({square(0, 0, 10)});
    CHECK(map.lookup({5, -1}) == doctest::Approx(0.125f));  // 上の辺の真ん中
    CHECK(map.lookup({11, 5}) == doctest::Approx(0.375f));  // 右の辺の真ん中
    CHECK(map.lookup({1, 9}) == doctest::Approx(0.75f).epsilon(0.03));
    CHECK(map.lookup({-0.5f, 0.2f}) > 0.9f);  // 左の辺の上の端 (1 の手前)
}

TEST_CASE("ContourLoopMap: 格子で探しても全部の辺を調べたときと同じ結果") {
    // 星形・穴・細かい円を混ぜた輪郭で、内外の点を比べる
    std::vector<Contour> contours;
    Contour star;
    for (int i = 0; i < 400; ++i) {
        const float a = static_cast<float>(i) * 6.2831853f / 400.0f;
        const float r = (i % 2 == 0) ? 120.0f : 70.0f + static_cast<float>(i % 7);
        star.push_back({200.0f + r * std::cos(a), 150.0f + r * std::sin(a)});
    }
    contours.push_back(star);
    contours.push_back(reversed(square(180, 130, 40)));
    Contour circle;
    for (int i = 0; i < 900; ++i) {
        const float a = static_cast<float>(i) * 6.2831853f / 900.0f;
        circle.push_back({520.0f + 30.0f * std::cos(a), 60.0f + 30.0f * std::sin(a)});
    }
    contours.push_back(circle);
    contours.push_back(square(0, 0, 0.5f));  // ごく小さい輪郭
    const ContourLoopMap map(contours);
    std::uint32_t seed = 12345;
    const auto rnd = [&seed](float lo, float hi) {
        seed = seed * 1664525u + 1013904223u;
        return lo + (hi - lo) * static_cast<float>(seed >> 8) / static_cast<float>(1u << 24);
    };
    int checked = 0;
    for (int i = 0; i < 4000; ++i) {
        const Vec2 p{rnd(-100.0f, 700.0f), rnd(-100.0f, 400.0f)};
        float pa = -1.0f, pb = -1.0f;
        const float a = map.lookup(p, &pa);
        const float b = map.lookup_exhaustive(p, &pb);
        CHECK(a == b);
        CHECK(pa == pb);
        ++checked;
    }
    // 輪郭の頂点そのもの (距離 0 で辺 2 本が同点) も同じ辺を選ぶ
    for (const auto& c : contours) {
        for (const Vec2 v : c) {
            CHECK(map.lookup(v) == map.lookup_exhaustive(v));
        }
    }
    CHECK(checked == 4000);
    CHECK(ContourLoopMap({}).lookup({1, 2}) == 0.0f);
}

TEST_CASE("extrude: 側面とベベルは輪郭に沿った位置を持ち、三角形の中で継ぎ目をまたがない") {
    for (const auto sides : {BevelSides::None, BevelSides::Both}) {
        ExtrudeParams p;
        p.depth = 12;
        p.bevel.sides = sides;
        p.bevel.profile = BevelProfile::Round;
        p.bevel.width = 3;
        p.bevel.depth = 3;
        p.bevel.segments = 4;
        const ExtrudedGlyph g = extrude(shape_of({square(0, 0, 30), reversed(square(10, 10, 10))}), p);
        REQUIRE(g.walls.size() % 3 == 0);
        for (size_t i = 0; i < g.walls.size(); i += 3) {
            for (size_t k = 0; k < 3; ++k) {
                CHECK(g.walls[i + k].contour_loop >= -1.0f);
                CHECK(g.walls[i + k].contour_loop <= 2.0f);
            }
            CHECK(loop_span(g.walls[i], g.walls[i + 1], g.walls[i + 2]) < 0.3f);  // 辺 1 本 (周の 1/4) と角の分まで
        }
        for (const auto& v : g.caps) CHECK(v.contour_loop == MeshVertex::kNoContourLoop);
        // 外側の輪郭の右上の角は 0.25、穴の右下の角 (20,20) は 0.5 (側面もベベルの外周も同じ値)
        int found = 0;
        for (const auto& v : g.walls) {
            if (v.face.group == FaceGroup::Front || v.face.group == FaceGroup::Back) continue;
            if (v.pos.x == doctest::Approx(30.0f) && v.pos.y == doctest::Approx(0.0f)) {
                CHECK(v.contour_loop - std::floor(v.contour_loop) == doctest::Approx(0.25f));
                ++found;
            }
            if (v.pos.x == doctest::Approx(20.0f) && v.pos.y == doctest::Approx(20.0f)) {
                CHECK(v.contour_loop - std::floor(v.contour_loop) == doctest::Approx(0.5f));
                ++found;
            }
        }
        CHECK(found > 0);
    }
}

TEST_CASE("光走査 (一周): 光は等間隔に並び、継ぎ目をまたいでも続く") {
    // 中心 0、幅 0.1、くっきり: 0.05 まで 1
    CHECK(bevel_scan_loop_profile(0.0f, 0.0f, 0.1f, 0.0f, 1) == doctest::Approx(1.0f));
    CHECK(bevel_scan_loop_profile(0.98f, 0.0f, 0.1f, 0.0f, 1) == doctest::Approx(1.0f));  // 継ぎ目の向こう側
    CHECK(bevel_scan_loop_profile(1.02f, 0.0f, 0.1f, 0.0f, 1) == doctest::Approx(1.0f));  // ずらした値
    CHECK(bevel_scan_loop_profile(0.5f, 0.0f, 0.1f, 0.0f, 1) == 0.0f);
    // 4 個: 0.25 ごとに光る
    for (const float u : {0.1f, 0.35f, 0.6f, 0.85f}) CHECK(bevel_scan_loop_profile(u, 0.1f, 0.05f, 0.5f, 4) == doctest::Approx(1.0f));
    CHECK(bevel_scan_loop_profile(0.225f, 0.1f, 0.05f, 0.5f, 4) == 0.0f);
    // 側面・ベベル以外には当たらない
    CHECK(bevel_scan_loop_profile(MeshVertex::kNoContourLoop, 0.0f, 1.0f, 0.5f, 1) == 0.0f);
    // 中心: 時計回りは位置のまま、反時計回りは逆に進む
    BevelScanParams p;
    p.position = 0.3f;
    CHECK(bevel_scan_loop_center(p) == doctest::Approx(0.3f));
    p.inward = false;
    CHECK(bevel_scan_loop_center(p) == doctest::Approx(0.7f));
    p.position = 1.25f;
    p.inward = true;
    CHECK(bevel_scan_loop_center(p) == doctest::Approx(0.25f));
    CHECK(bevel_scan_slot_mask(false, true) == 0x6u);
}
