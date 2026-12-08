#pragma once
// 3Dテキスト コア: 外側発光 (文字・縁取りの外側に、一定の幅でにじむ光)
//
// ブルーム (明るい所が明るさに応じてにじむ) と違い、形の外側に「幅」だけの光の帯を付ける。
// 1. 覆う割合 α がしきい値 (0.5) 以上の画素を「形の中」とし、
// 2. ジャンプフラッディング (Rong & Tan 2006) で、外側の画素ごとに一番近い「形の中」の画素を探し、
// 3. その距離 d から光の強さ = 1 - smoothstep(幅 × (1 - ぼかし), 幅, d) を決め、
// 4. 形の後ろに重ねる (乗算済みα: c' = c + 光 × (1 - c.a))。
// B方式のシェーダ (bloom.hlsl の psjfainit / psjfastep、post.hlsl) はここの手順と式を写したもの。
#include <vector>

#include "text3d/bloom.hpp"
#include "text3d/math.hpp"

namespace text3d {

struct OuterGlowParams {
    float intensity = 0.0f;  // 光の明るさ (HDR。1 で色そのもの)。0 ならなし
    float width = 0.02f;     // 光の幅 (画像の高さに対する割合)
    float softness = 1.0f;   // 0 = 幅いっぱいまで一定でくっきり切れる、1 = 形の縁から外へなめらかに消える
    Vec3 color{1.0f, 0.85f, 0.3f};  // 光の色 (リニア)
};

inline constexpr float kOuterGlowSeedAlpha = 0.5f;
inline constexpr float kNoSeed = -1.0e9f;  // 近くに形の中の画素がない

// 幅 (画素)。画像の高さ × width、0〜kMaxOuterGlowWidth
inline constexpr int kMaxOuterGlowWidth = 512;
float outer_glow_width_px(const OuterGlowParams& params, int image_height);

// ジャンプフラッディングの最初の歩幅 (幅以上の 2 のべき、1 以上)。歩幅を半分ずつ 1 まで回す
int outer_glow_first_step(float width_px);

// 各画素の一番近い「形の中」の画素の座標 (画素の中心。見つからなければ kNoSeed)
std::vector<Vec2f> outer_glow_seeds(const HdrImage& hdr, float width_px);

// 距離 d (画素) での光の強さ 0〜1
float outer_glow_profile(float d, float width_px, float softness);

// hdr (乗算済みα) の形の外側に光を足す
void apply_outer_glow(HdrImage& hdr, const OuterGlowParams& params);

// GPU の post.hlsl と同じ順: ブルーム・グリントは元の画像から作り、外側発光を重ねてから足す
void apply_glow(HdrImage& hdr, const BloomParams& bloom, const GlintParams& glint, const OuterGlowParams& outer);

}  // namespace text3d
