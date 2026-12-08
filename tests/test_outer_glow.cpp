#include <doctest.h>

#include <cmath>

#include "text3d/outer_glow.hpp"

using namespace text3d;

namespace {

// 円と四角の形 (α 1) の画像
HdrImage shapes(int w, int h) {
    HdrImage img(w, h);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float cx = static_cast<float>(x) - 30.0f, cy = static_cast<float>(y) - 30.0f;
            const bool circle = cx * cx + cy * cy < 12.0f * 12.0f;
            const bool rect = x >= 60 && x < 70 && y >= 20 && y < 50;
            if (circle || rect) img.at(x, y) = {0.5f, 0.5f, 0.5f, 1.0f};
        }
    }
    return img;
}

}  // namespace

TEST_CASE("外側発光: ジャンプフラッディングの距離は総当たりとほぼ同じ") {
    const HdrImage img = shapes(96, 64);
    const float width_px = 20.0f;
    CHECK(outer_glow_first_step(width_px) == 32);
    CHECK(outer_glow_first_step(0.5f) == 1);
    const auto seeds = outer_glow_seeds(img, width_px);
    int checked = 0;
    for (int y = 0; y < img.height; ++y) {
        for (int x = 0; x < img.width; ++x) {
            // 総当たりの一番近い形の中の画素までの距離
            float best = 1e30f;
            for (int qy = 0; qy < img.height; ++qy) {
                for (int qx = 0; qx < img.width; ++qx) {
                    if (img.at(qx, qy).w < 0.5f) continue;
                    const float dx = static_cast<float>(qx - x), dy = static_cast<float>(qy - y);
                    best = std::min(best, dx * dx + dy * dy);
                }
            }
            best = std::sqrt(best);
            if (best > width_px) continue;
            const Vec2f s = seeds[static_cast<size_t>(y) * static_cast<size_t>(img.width) + static_cast<size_t>(x)];
            REQUIRE(s.x > kNoSeed * 0.5f);
            const float d = std::hypot(s.x - (static_cast<float>(x) + 0.5f), s.y - (static_cast<float>(y) + 0.5f));
            CHECK(d <= best + 1.0f);
            CHECK(d >= best - 1e-3f);
            ++checked;
        }
    }
    CHECK(checked > 1000);
}

TEST_CASE("外側発光: 幅の中だけ光り、形の中は変わらない") {
    CHECK(outer_glow_profile(0.0f, 10.0f, 1.0f) == doctest::Approx(1.0f));
    CHECK(outer_glow_profile(10.0f, 10.0f, 1.0f) == 0.0f);
    CHECK(outer_glow_profile(5.0f, 10.0f, 1.0f) == doctest::Approx(0.5f));
    // ぼかし 0: 幅いっぱいまで一定
    CHECK(outer_glow_profile(9.5f, 10.0f, 0.0f) == doctest::Approx(1.0f));
    CHECK(outer_glow_profile(10.5f, 10.0f, 0.0f) == 0.0f);
    CHECK(outer_glow_profile(1.0f, 0.0f, 1.0f) == 0.0f);

    HdrImage img = shapes(96, 64);
    const HdrImage before = img;
    OuterGlowParams p;
    p.intensity = 1.0f;
    p.width = 8.0f / 64.0f;  // 8 画素
    p.softness = 0.0f;
    p.color = {1.0f, 0.0f, 0.0f};
    CHECK(outer_glow_width_px(p, 64) == doctest::Approx(8.0f));
    apply_outer_glow(img, p);
    CHECK(img.at(30, 30).x == doctest::Approx(before.at(30, 30).x));  // 形の中
    CHECK(img.at(30, 30).w == doctest::Approx(1.0f));
    CHECK(img.at(30, 13).x == doctest::Approx(1.0f));  // 円の上 4 画素ほど外: 赤く光る
    CHECK(img.at(30, 13).w == doctest::Approx(1.0f));
    CHECK(img.at(30, 13).y == 0.0f);
    CHECK(img.at(30, 3).w == 0.0f);  // 幅より外
    CHECK(img.at(90, 60).w == 0.0f);
    // 強さ 0 はなし
    HdrImage none = shapes(96, 64);
    apply_outer_glow(none, OuterGlowParams{});
    CHECK(none.at(30, 13).w == 0.0f);
}
