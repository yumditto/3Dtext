#include <doctest.h>

#include "text3d/shine.hpp"

using namespace text3d;

TEST_CASE("シャイン: 帯の中心は文字の外側から外側まで動く") {
    Bounds b{{-100, -50, 0}, {100, 50, 10}};
    ShineParams p;
    p.angle_deg = 0.0f;
    p.width = 40.0f;
    p.position = 0.0f;
    CHECK(shine_center(b, p) == doctest::Approx(-120.0f));
    p.position = 1.0f;
    CHECK(shine_center(b, p) == doctest::Approx(120.0f));
    p.position = 0.5f;
    CHECK(shine_center(b, p) == doctest::Approx(0.0f));
    // 45 度: 角の (100,50) が一番先
    p.angle_deg = 45.0f;
    p.position = 1.0f;
    CHECK(shine_center(b, p) == doctest::Approx(150.0f * 0.70710678f + 20.0f).epsilon(1e-4));
}

TEST_CASE("シャイン: 帯の中は 1、外は 0、ぼかしで滑らかに落ちる") {
    const Vec2 d = shine_direction(0.0f);
    CHECK(shine_profile({0, 0, 0}, d, 0.0f, 40.0f, 0.5f) == doctest::Approx(1.0f));
    CHECK(shine_profile({9, 0, 0}, d, 0.0f, 40.0f, 0.5f) == doctest::Approx(1.0f));   // 内側 (10px まで)
    CHECK(shine_profile({25, 0, 0}, d, 0.0f, 40.0f, 0.5f) == doctest::Approx(0.0f));  // 外 (20px より外)
    const float mid = shine_profile({15, 0, 0}, d, 0.0f, 40.0f, 0.5f);
    CHECK(mid == doctest::Approx(0.5f));
    // 向きに直交する方向には変わらない
    CHECK(shine_profile({0, 300, 0}, d, 0.0f, 40.0f, 0.5f) == doctest::Approx(1.0f));
    // 幅 0 は無し
    CHECK(shine_profile({0, 0, 0}, d, 0.0f, 0.0f, 0.5f) == doctest::Approx(0.0f));
    // 正の角度は「/」の向き: y 下の座標で右下へ進む
    const Vec2 d30 = shine_direction(30.0f);
    CHECK(d30.x > 0.0f);
    CHECK(d30.y > 0.0f);
}

TEST_CASE("シャイン: 自動で流す位置") {
    CHECK(shine_auto_position(0.0, 0.5, 0.0, 1.0) == doctest::Approx(0.0f));
    CHECK(shine_auto_position(1.0, 0.5, 0.0, 1.0) == doctest::Approx(0.5f));
    CHECK(shine_auto_position(5.0, 0.5, 0.0, 1.0) == doctest::Approx(1.0f));  // 1 回だけ
    CHECK(shine_auto_position(3.25, 0.0, 2.0, 0.5) == doctest::Approx(1.0f));  // 2 秒ごと: 1.25 秒目は流れ終わり
    CHECK(shine_auto_position(2.25, 0.0, 2.0, 0.5) == doctest::Approx(0.5f));
    CHECK(shine_auto_position(2.75, 0.0, 2.0, 0.5) == doctest::Approx(1.0f));
}

TEST_CASE("シャイン: 当てる面のビット") {
    CHECK(shine_slot_mask(ShineTarget::TextFrontBevel) == 0x3u);
    CHECK(shine_slot_mask(ShineTarget::AllFrontBevel) == 0x33333u);
    CHECK(shine_slot_mask(ShineTarget::Everything) == 0xfffffu);
}

TEST_CASE("光走査: 線の中心は外から外へ動き、ベベル以外には当たらない") {
    BevelScanParams p;
    p.width = 0.2f;
    p.position = 0.0f;
    CHECK(bevel_scan_center(p) == doctest::Approx(-0.1f));
    p.position = 1.0f;
    CHECK(bevel_scan_center(p) == doctest::Approx(1.1f));
    p.position = 0.5f;
    CHECK(bevel_scan_center(p) == doctest::Approx(0.5f));
    // 内側 → 外周 は反対の位置から
    p.position = 0.0f;
    p.inward = false;
    CHECK(bevel_scan_center(p) == doctest::Approx(1.1f));
    p.position = 0.25f;
    CHECK(bevel_scan_center(p) == doctest::Approx(1.0f - (-0.1f + 1.2f * 0.25f)));

    // 位置 0・1 ではベベルのどこにも当たらない
    for (const float pos : {0.0f, 1.0f}) {
        BevelScanParams q;
        q.position = pos;
        const float c = bevel_scan_center(q);
        for (int i = 0; i <= 10; ++i) CHECK(bevel_scan_profile(static_cast<float>(i) / 10.0f, c, q.width, q.softness) == 0.0f);
    }
    // 中心で 1、ぼかしの外で 0、ベベル以外 (負) は 0
    CHECK(bevel_scan_profile(0.4f, 0.4f, 0.2f, 0.5f) == doctest::Approx(1.0f));
    CHECK(bevel_scan_profile(0.44f, 0.4f, 0.2f, 0.5f) == doctest::Approx(1.0f));
    CHECK(bevel_scan_profile(0.55f, 0.4f, 0.2f, 0.5f) == 0.0f);
    const float mid = bevel_scan_profile(0.475f, 0.4f, 0.2f, 0.5f);
    CHECK(mid > 0.0f);
    CHECK(mid < 1.0f);
    CHECK(bevel_scan_profile(-1.0f, 0.0f, 1.0f, 0.5f) == 0.0f);
    CHECK(bevel_scan_profile(0.5f, 0.5f, 0.0f, 0.5f) == 0.0f);

    // 当てる面: 面 1 (ベベル) のビットだけ
    CHECK(bevel_scan_slot_mask(false) == 0x2u);
    const std::uint32_t all = bevel_scan_slot_mask(true);
    for (int slot = 0; slot < (kMaxBorderLayers + 1) * 4; ++slot) CHECK(((all >> slot) & 1u) == (slot % 4 == 1 ? 1u : 0u));
}
