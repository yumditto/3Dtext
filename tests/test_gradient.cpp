#include <doctest.h>

#include "text3d/gradient.hpp"

using namespace text3d;

namespace {
ColorGradient three_colors() {
    ColorGradient g;
    g.enabled = true;
    g.count = 3;
    g.stops[0] = {{1, 0, 0}, 1.0f};  // わざと逆順 (並べ替える)
    g.stops[1] = {{0, 1, 0}, 0.5f};
    g.stops[2] = {{0, 0, 1}, 0.0f};
    sort_gradient_stops(g);
    return g;
}
}  // namespace

TEST_CASE("グラデーション: 位置の順に並べ、間を補間する") {
    const ColorGradient g = three_colors();
    CHECK(g.stops[0].color.z == 1.0f);
    CHECK(g.stops[2].color.x == 1.0f);
    CHECK(sample_gradient(g, 0.0f).z == doctest::Approx(1.0f));
    CHECK(sample_gradient(g, 0.25f).z == doctest::Approx(0.5f));
    CHECK(sample_gradient(g, 0.25f).y == doctest::Approx(0.5f));
    CHECK(sample_gradient(g, 0.5f).y == doctest::Approx(1.0f));
    CHECK(sample_gradient(g, 1.0f).x == doctest::Approx(1.0f));
    // 色なしは白、1 つならその色
    ColorGradient none;
    CHECK(sample_gradient(none, 0.3f).x == 1.0f);
    ColorGradient one;
    one.count = 1;
    one.stops[0] = {{0.2f, 0.3f, 0.4f}, 0.7f};
    CHECK(sample_gradient(one, 0.1f).y == doctest::Approx(0.3f));
    CHECK(sample_gradient(one, 0.9f).y == doctest::Approx(0.3f));
}

TEST_CASE("グラデーション: 角度 0 は上から下、90 は左から右") {
    float lo = 0.0f, hi = 0.0f;
    Vec2 d = gradient_direction(0.0f);
    gradient_extent({-10, -20}, {10, 20}, d, lo, hi);
    CHECK(lo == doctest::Approx(-20.0f));
    CHECK(hi == doctest::Approx(20.0f));
    CHECK(gradient_param({0, -20}, d, lo, hi) == doctest::Approx(0.0f));  // 上 (y 小)
    CHECK(gradient_param({0, 20}, d, lo, hi) == doctest::Approx(1.0f));
    d = gradient_direction(90.0f);
    gradient_extent({-10, -20}, {10, 20}, d, lo, hi);
    CHECK(gradient_param({-10, 0}, d, lo, hi) == doctest::Approx(0.0f).epsilon(1e-4));
    CHECK(gradient_param({10, 0}, d, lo, hi) == doctest::Approx(1.0f).epsilon(1e-4));
    // 範囲が 0 なら真ん中
    CHECK(gradient_param({3, 3}, d, 1.0f, 1.0f) == doctest::Approx(0.5f));
}

TEST_CASE("グラデーション: 掛ける・置き換える、当てない面は変えない") {
    ColorGradient g = three_colors();
    PbrMaterial m;
    m.base_color = {0.5f, 0.5f, 0.5f};
    PbrMaterial a = m;
    apply_gradient(g, 0, {0, -20, 0}, {-10, -20}, {10, 20}, a);  // 上端 = 青
    CHECK(a.base_color.x == doctest::Approx(0.0f));
    CHECK(a.base_color.z == doctest::Approx(0.5f));
    g.blend = GradientBlend::Replace;
    PbrMaterial r = m;
    apply_gradient(g, 1, {0, 20, 0}, {-10, -20}, {10, 20}, r);  // ベベル・下端 = 赤
    CHECK(r.base_color.x == doctest::Approx(1.0f));
    PbrMaterial side = m;
    apply_gradient(g, 2, {0, 20, 0}, {-10, -20}, {10, 20}, side);  // 側面は当てない
    CHECK(side.base_color.x == doctest::Approx(0.5f));
    g.enabled = false;
    PbrMaterial off = m;
    apply_gradient(g, 0, {0, 20, 0}, {-10, -20}, {10, 20}, off);
    CHECK(off.base_color.x == doctest::Approx(0.5f));
}

TEST_CASE("グラデーション: 当てる所のビット (側面も選べる)") {
    CHECK(gradient_slot_mask(GradientTarget::TextFrontBevel) == 0x3u);
    CHECK(gradient_slot_mask(GradientTarget::TextWithSide) == 0x7u);
    CHECK(gradient_slot_mask(GradientTarget::TextSide) == 0x4u);
    const std::uint32_t all = gradient_slot_mask(GradientTarget::AllWithSide);
    for (int slot = 0; slot < kMeshMaterialSlots; ++slot) CHECK(((all >> slot) & 1u) == (slot % 4 != 3 ? 1u : 0u));
    // 側面 (面 2) にも同じ xy の位置の色が掛かる
    ColorGradient g;
    g.enabled = true;
    g.count = 2;
    g.stops[0] = {{1.0f, 0.0f, 0.0f}, 0.0f};
    g.stops[1] = {{0.0f, 0.0f, 1.0f}, 1.0f};
    g.slot_mask = gradient_slot_mask(GradientTarget::TextWithSide);
    PbrMaterial side;
    side.base_color = {1.0f, 1.0f, 1.0f};
    apply_gradient(g, 2, Vec3{5.0f, 0.0f, 30.0f}, Vec2{0.0f, 0.0f}, Vec2{10.0f, 10.0f}, side);  // 上端 → 赤
    CHECK(side.base_color.x == doctest::Approx(1.0f));
    CHECK(side.base_color.z == doctest::Approx(0.0f));
}
