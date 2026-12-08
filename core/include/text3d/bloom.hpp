#pragma once
// 3Dテキスト コア: ブルーム (明るい所が周りににじむ光)
//
// HDR (リニア、露出をかけた後、乗算済みα) の画像から、しきい値より明るい所を抜き出し、
// 半分ずつ縮小しながらぼかしてから、拡大しながら重ねて元の画像に足す (デュアルフィルタ方式)。
//   1. 抜き出し: 全体を 1/2 に縮小しながら、なめらかなしきい値 (bloom_prefilter) をかける → down[0]
//   2. 縮小: down[i] = 縮小 (down[i-1])                 (i = 1 … N-1)
//   3. 拡大: up[N-1] = down[N-1]、up[i] = lerp(down[i], 拡大 (up[i+1]), scatter)
//   4. 合成: 元の画素 + up[0] (双線形で引き伸ばす) × intensity (bloom_composite)
// 縮小の段の数は画像の短い辺から決めるので、解像度が違っても画像に対する広がりはほぼ同じになる。
//
// B方式のシェーダ (plugin/bcommon/shaders/bloom.hlsl、post.hlsl) はここの式を写したもの。
// CPU の試し描き (tools/preview) と単体テストはこの実装を使うので、式を変えるときは両方を揃える。
#include <vector>

#include "text3d/camera.hpp"
#include "text3d/math.hpp"

namespace text3d {

struct BloomParams {
    float intensity = 0.0f;  // にじみの強さ。0 ならブルームなし
    float threshold = 1.0f;  // これより明るい (RGB の最大がこれを超える) 所がにじむ。HDR の値 (1 = 白)
    float knee = 0.5f;       // しきい値の前後をなめらかにする幅 (しきい値に対する割合, 0〜1)
    float scatter = 0.7f;    // 0〜1。大きいほど遠くまで広がる
    int max_levels = 8;      // 縮小の段の数の上限
};

// 乗算済みαの HDR 画像 (リニア)。左上から行ごと
struct HdrImage {
    int width = 0;
    int height = 0;
    std::vector<Vec4> pixels;

    HdrImage() = default;
    HdrImage(int w, int h) : width(w), height(h), pixels(static_cast<std::size_t>(w) * static_cast<std::size_t>(h)) {}
    Vec4& at(int x, int y) { return pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)]; }
    const Vec4& at(int x, int y) const {
        return pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)];
    }
};

// 縮小の段の数 (1 以上)。短い辺を半分ずつにして 8px 程度になるまで、max_levels まで
int bloom_level_count(int width, int height, int max_levels);
// 段 i (0 = 1/2) の大きさ
int bloom_level_size(int full, int level);

// なめらかなしきい値 (Unity の Bloom と同じ式)
Vec3 bloom_prefilter(Vec3 c, float threshold, float knee);

// 双線形補間で読む (テクスチャ座標 0〜1、画素の中心は (i + 0.5) / 幅、端は止める)。D3D の LINEAR + CLAMP と同じ
Vec4 sample_bilinear(const HdrImage& img, float u, float v);

// 1/2 に縮小 (中心 4 + 斜め 4 方向の 8 タップ)。dst_w/dst_h は縮小後の大きさ
HdrImage bloom_downsample(const HdrImage& src, int dst_w, int dst_h);
// 2 倍に拡大 (テントフィルタの 8 タップ)
HdrImage bloom_upsample(const HdrImage& src, int dst_w, int dst_h);

// にじみ (up[0]、元の 1/2 の大きさ、rgb だけ使う)。intensity <= 0 なら空
HdrImage compute_bloom(const HdrImage& hdr, const BloomParams& params);

// 元の画素 (乗算済みα) ににじみを足す。にじみは文字の外にも出るので、その明るさの分だけ不透明度を上げる:
//   a' = a + g (1 - a)、g = saturate(にじみの RGB の最大)。色 (乗算済み) はそのまま足す
Vec4 bloom_composite(Vec4 pixel, Vec3 bloom);

// 画像全体にブルームをかける (CPU の試し描き用)
void apply_bloom(HdrImage& hdr, const BloomParams& params);

}  // namespace text3d
