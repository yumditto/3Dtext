#include <doctest.h>

#include <algorithm>

#include "text3d/bloom.hpp"
#include "text3d/environment.hpp"
#include "text3d/lighting.hpp"
#include "text3d/pbr.hpp"

using namespace text3d;

TEST_CASE("ブルーム: 段の数と大きさ") {
    CHECK(bloom_level_size(1920, 0) == 960);
    CHECK(bloom_level_size(1920, 3) == 120);
    CHECK(bloom_level_size(3, 4) == 1);
    // 1080 → 540, 270, 135, 67, 33, 16, 8 の 7 段
    CHECK(bloom_level_count(1920, 1080, 8) == 7);
    CHECK(bloom_level_count(1920, 1080, 3) == 3);
    CHECK(bloom_level_count(4, 4, 8) == 1);
}

TEST_CASE("ブルーム: しきい値より暗い所はにじまない") {
    CHECK(bloom_prefilter({0.2f, 0.2f, 0.2f}, 1.0f, 0.0f).x == doctest::Approx(0.0f));
    const Vec3 bright = bloom_prefilter({3.0f, 1.5f, 0.0f}, 1.0f, 0.5f);
    CHECK(bright.x == doctest::Approx(2.0f));  // 超えた分 (3 - 1) が、色の比を保って残る
    CHECK(bright.y == doctest::Approx(1.0f));
    // しきい値の近くはなめらか (knee の中では 0 より大きく、超えた分より大きい)
    const Vec3 soft = bloom_prefilter({1.0f, 1.0f, 1.0f}, 1.0f, 0.5f);
    CHECK(soft.x > 0.0f);
    CHECK(soft.x < 0.5f);
}

TEST_CASE("ブルーム: 双線形補間は D3D の LINEAR + CLAMP と同じ") {
    HdrImage img(2, 1);
    img.at(0, 0) = {0, 0, 0, 0};
    img.at(1, 0) = {1, 1, 1, 1};
    CHECK(sample_bilinear(img, 0.25f, 0.5f).x == doctest::Approx(0.0f));
    CHECK(sample_bilinear(img, 0.5f, 0.5f).x == doctest::Approx(0.5f));
    CHECK(sample_bilinear(img, 0.0f, 0.5f).x == doctest::Approx(0.0f));  // 端は止める
    CHECK(sample_bilinear(img, 1.0f, 0.5f).x == doctest::Approx(1.0f));
}

TEST_CASE("ブルーム: 縮小・拡大は一様な画像を変えない") {
    HdrImage img(16, 8);
    std::fill(img.pixels.begin(), img.pixels.end(), Vec4{2.0f, 1.0f, 0.5f, 1.0f});
    const HdrImage d = bloom_downsample(img, 8, 4);
    CHECK(d.at(3, 2).x == doctest::Approx(2.0f));
    const HdrImage u = bloom_upsample(d, 16, 8);
    CHECK(u.at(0, 0).y == doctest::Approx(1.0f));
    CHECK(u.at(15, 7).z == doctest::Approx(0.5f));
}

TEST_CASE("ブルーム: 明るい点の周りに光がにじみ、文字の外の不透明度が上がる") {
    HdrImage img(64, 64);
    for (int y = 30; y < 34; ++y) {
        for (int x = 30; x < 34; ++x) img.at(x, y) = {20.0f, 4.0f, 20.0f, 1.0f};  // 紫に強く光る
    }
    BloomParams bp;
    bp.intensity = 1.0f;
    bp.threshold = 1.0f;
    HdrImage out = img;
    apply_bloom(out, bp);
    // 点から離れた所 (元は透明) に、紫の光と不透明度が出る
    const Vec4 near = out.at(38, 32);
    CHECK(near.x > 0.0f);
    CHECK(near.x > near.y);
    CHECK(near.w > 0.0f);
    CHECK(near.w <= 1.0f);
    // 遠いほど弱い
    CHECK(out.at(44, 32).x < near.x);
    // 中心は元より明るい
    CHECK(out.at(31, 31).x > 20.0f);
    // 強さ 0 なら変わらない
    HdrImage same = img;
    bp.intensity = 0.0f;
    apply_bloom(same, bp);
    CHECK(same.at(38, 32).w == doctest::Approx(0.0f));
}

TEST_CASE("ブルーム: 合成は乗算済みα") {
    const Vec4 a = bloom_composite({0, 0, 0, 0}, {0.5f, 0.25f, 0.0f});
    CHECK(a.w == doctest::Approx(0.5f));
    CHECK(a.x == doctest::Approx(0.5f));
    const Vec4 b = bloom_composite({0.3f, 0.3f, 0.3f, 1.0f}, {0.5f, 0.0f, 0.0f});
    CHECK(b.w == doctest::Approx(1.0f));
    CHECK(b.x == doctest::Approx(0.8f));
}

TEST_CASE("発光: 光が当たらなくても emission の分だけ明るい") {
    PbrMaterial m = preset_material(MaterialPreset::BlackPlastic);
    EnvMips env;
    EnvImage black;
    black.width = 8;
    black.height = 4;
    black.texels.assign(32, Vec3{0, 0, 0});
    env.levels = {black};
    LightingParams lp;
    lp.key_light = 0.0f;
    const Vec3 dark = shade_surface(m, {0, 0, -1}, {0, 0, -1}, env, lp);
    m.emission = {2.0f, 0.0f, 1.0f};
    const Vec3 lit = shade_surface(m, {0, 0, -1}, {0, 0, -1}, env, lp);
    CHECK(lit.x - dark.x == doctest::Approx(2.0f * lp.exposure));
    CHECK(lit.y - dark.y == doctest::Approx(0.0f));
    CHECK(lit.z - dark.z == doctest::Approx(1.0f * lp.exposure));
}
