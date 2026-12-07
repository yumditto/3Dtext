#include <doctest.h>

#include <cmath>

#include "text3d/mesh.hpp"
#include "text3d/shading.hpp"
#include "text3d/spike_scene.hpp"

using namespace text3d;

namespace {

// 全四角形が「winding_normal が外向き法線の逆向き」(= SDK サンプルと同じ頂点順) か
void check_winding_convention(const QuadList& q) {
    REQUIRE(q.size() % 4 == 0);
    for (size_t i = 0; i < q.size(); i += 4) {
        const Vec3 w = winding_normal(&q[i]);
        if (length(w) < 1e-6f) continue;  // 完全に縮退した四角形は判定しない
        const Vec3 n = q[i].normal + q[i + 1].normal + q[i + 2].normal + q[i + 3].normal;
        CHECK(dot(w, n) < 0.0f);
    }
}

bool same_color(ColorRGBA a, ColorRGBA b) { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; }

}  // namespace

TEST_CASE("make_quad: 視点(-z)を向き、SDKサンプルと同じ頂点順") {
    const auto q = make_quad({10, 20, 30}, 100, 50, Mat3{}, spike::kRed);
    REQUIRE(q.size() == 4);
    CHECK(q[0].normal.z == doctest::Approx(-1.0f));
    CHECK(q[0].pos.x == doctest::Approx(-40.0f));
    CHECK(q[0].pos.y == doctest::Approx(-5.0f));
    CHECK(q[2].pos.x == doctest::Approx(60.0f));
    CHECK(q[2].pos.y == doctest::Approx(45.0f));
    check_winding_convention(q);
}

TEST_CASE("make_uv_sphere: SDKサンプルと同じ頂点順で、法線は外向き単位ベクトル") {
    const auto q = make_uv_sphere(50.0f, 12, spike::kWhite);
    CHECK(q.size() == 12 * 12 * 4);
    for (const auto& v : q) {
        CHECK(length(v.pos) == doctest::Approx(50.0f).epsilon(1e-4));
        CHECK(length(v.normal) == doctest::Approx(1.0f).epsilon(1e-4));
    }
    check_winding_convention(q);
    CHECK(make_uv_sphere(1.0f, 0, spike::kWhite).size() == 3 * 3 * 4);
}

TEST_CASE("compute_bounds") {
    CHECK(compute_bounds({}).max.x == 0.0f);
    const auto b = compute_bounds(make_uv_sphere(10.0f, 16, spike::kWhite));
    CHECK(b.min.y == doctest::Approx(-10.0f));
    CHECK(b.max.y == doctest::Approx(10.0f));
}

TEST_CASE("rotate / translate は位置と法線を正しく動かす") {
    auto q = make_quad({0, 0, 0}, 2, 2, Mat3{}, spike::kRed);
    rotate(q, rotation_y(180.0f));
    translate(q, {0, 0, 5});
    CHECK(q[0].normal.z == doctest::Approx(1.0f));
    CHECK(q[0].pos.z == doctest::Approx(5.0f));
    check_winding_convention(q);
}

TEST_CASE("spike::make_cube: 6面が外向きで、奥の面が最後") {
    const float s = 100.0f;
    const auto q = spike::make_cube(s);
    REQUIRE(q.size() == 24);
    check_winding_convention(q);
    for (size_t i = 0; i < q.size(); i += 4) {
        Vec3 c{};
        for (size_t k = 0; k < 4; ++k) c = c + q[i + k].pos * 0.25f;
        CHECK(length(c) == doctest::Approx(s * 0.5f));
        CHECK(dot(normalize(c), q[i].normal) == doctest::Approx(1.0f));
        for (size_t k = 0; k < 4; ++k) {
            CHECK(std::abs(q[i + k].pos.x) == doctest::Approx(s * 0.5f));
            CHECK(std::abs(q[i + k].pos.y) == doctest::Approx(s * 0.5f));
            CHECK(std::abs(q[i + k].pos.z) == doctest::Approx(s * 0.5f));
        }
    }
    CHECK(q[0].normal.z == doctest::Approx(-1.0f));   // 最初 = 手前
    CHECK(q[20].normal.z == doctest::Approx(1.0f));   // 最後 = 奥
    CHECK(q[8].normal.y == doctest::Approx(-1.0f));   // 上 (-y)
    CHECK(same_color(q[20].color, spike::kCyan));
}

TEST_CASE("spike::make_overlapping_quads: 描画順の切り替え") {
    const auto near_first = spike::make_overlapping_quads(100, 50, true);
    const auto far_first = spike::make_overlapping_quads(100, 50, false);
    REQUIRE(near_first.size() == 8);
    CHECK(near_first[0].pos.z == doctest::Approx(-25.0f));
    CHECK(same_color(near_first[0].color, spike::kRed));
    CHECK(far_first[0].pos.z == doctest::Approx(25.0f));
    CHECK(same_color(far_first[0].color, spike::kBlue));
    check_winding_convention(near_first);
}

TEST_CASE("spike::make_crossed_quads: 2枚目は原点を通り奥行きをまたぐ") {
    const auto q = spike::make_crossed_quads(100);
    REQUIRE(q.size() == 8);
    const auto b = compute_bounds(QuadList(q.begin() + 4, q.end()));
    CHECK(b.min.z < 0.0f);
    CHECK(b.max.z > 0.0f);
    check_winding_convention(q);
}

TEST_CASE("lambert / bake_lambert") {
    const Vec3 light{0, 0, 1};  // 視点側から奥へ進む光
    CHECK(lambert({0, 0, -1}, light, 0.2f) == doctest::Approx(1.0f));
    CHECK(lambert({0, 0, 1}, light, 0.2f) == doctest::Approx(0.2f));
    CHECK(lambert({1, 0, 0}, light, 0.0f) == doctest::Approx(0.0f));

    auto q = make_quad({0, 0, 0}, 1, 1, rotation_y(180.0f), ColorRGBA{0.5f, 0.5f, 0.5f, 0.5f});
    bake_lambert(q, light, 0.25f);
    CHECK(q[0].color.r == doctest::Approx(0.125f));
    CHECK(q[0].color.a == doctest::Approx(0.5f));
}
