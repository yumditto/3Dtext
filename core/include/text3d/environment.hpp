#pragma once
// 3Dテキスト コア: 環境マップ (金属に映り込む周囲の景色) の生成と、粗さごとのぼかし (プリフィルタ)
//
// 環境マップは正距円筒図法 (横 = 方位 360°, 縦 = 真上〜真下 180°) の HDR 画像。
// 方位と上下の取り方 (座標は core と同じ x右/y下/z奥):
//   - 上 = -y。v = 0 が真上、v = 1 が真下
//   - u = 0.5 が視点の方向 (-z、カメラのいる側)、u = 0 と 1 が奥 (+z)、u = 0.75 が右 (+x)
// GPU のシェーダ (scene.hlsl の env_uv) も同じ取り方をする。
//
// プリフィルタは GGX の重点サンプリングで、レベル i が粗さ i / (レベル数 - 1) に対応する。
// 各レベルの大きさは 1 つ前の半分なので、そのまま GPU テクスチャのミップマップになる。
#include <vector>

#include "text3d/math.hpp"
#include "text3d/outline.hpp"

namespace text3d {

struct EnvImage {
    int width = 0;
    int height = 0;
    std::vector<Vec3> texels;  // 行優先 (y * width + x)、リニアの HDR 値

    bool empty() const { return texels.empty(); }
    Vec3 at(int x, int y) const { return texels[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)]; }
    // バイリニア。u は折り返し、v は端で止める (GPU の WRAP / CLAMP サンプラと同じ)
    Vec3 sample_uv(float u, float v) const;
    Vec3 sample(Vec3 dir) const;
};

// 向き → 環境マップの座標 (u, v)。dir は正規化されていなくてもよい
Vec2 direction_to_equirect(Vec3 dir);
// 環境マップの座標 → 単位ベクトル
Vec3 equirect_to_direction(float u, float v);

// 環境を縦軸 (y) まわりに回す。シェーダの環境の回転と同じ向き
Vec3 rotate_environment_direction(Vec3 dir, float degrees);

// 撮影スタジオ風の手続き的な環境 (ソフトボックス・ストリップライト・グラデーション板)。
// 遊技文字の金属に、強い明暗の帯が映り込むように置いている
Vec3 studio_radiance(Vec3 dir);
// studio_radiance を width × width/2 の画像に焼く (width は 2 以上の偶数)
EnvImage make_studio_environment(int width);

// 縦横半分に縮める (2×2 の平均)
EnvImage downsample(const EnvImage& src);

struct EnvMips {
    std::vector<EnvImage> levels;  // [0] = 鏡 (粗さ 0) … [n-1] = 粗さ 1

    bool empty() const { return levels.empty(); }
    float level_for_roughness(float roughness) const;
    // 粗さに応じて 2 つのレベルを線形補間して読む (GPU の SampleLevel と同じ)
    Vec3 sample(Vec3 dir, float roughness) const;
};

// levels: 作るレベル数 (2 以上。src の幅を 2^(levels-1) で割り切れる範囲に丸める)
// samples: 1 画素あたりのサンプル数
EnvMips prefilter_environment(const EnvImage& src, int levels, int samples);

}  // namespace text3d
