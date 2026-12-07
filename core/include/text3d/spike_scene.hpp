#pragma once
// フェーズ0検証用のテストシーン (draw_poly の深度・透視・光源の挙動確認用)
// 本番機能ではないが、描画APIから切り離してテストできるようコアに置く
#include "text3d/mesh.hpp"

namespace text3d::spike {

inline constexpr ColorRGBA kRed{1.0f, 0.2f, 0.2f, 1.0f};
inline constexpr ColorRGBA kGreen{0.2f, 0.9f, 0.2f, 1.0f};
inline constexpr ColorRGBA kBlue{0.2f, 0.4f, 1.0f, 1.0f};
inline constexpr ColorRGBA kCyan{0.2f, 0.9f, 0.9f, 1.0f};
inline constexpr ColorRGBA kMagenta{0.9f, 0.2f, 0.9f, 1.0f};
inline constexpr ColorRGBA kYellow{1.0f, 0.9f, 0.2f, 1.0f};
inline constexpr ColorRGBA kWhite{1.0f, 1.0f, 1.0f, 1.0f};

// 画面に平行な2枚: 赤 = 手前 (z = -gap/2)、青 = 奥 (z = +gap/2)。x,y を size/2 ずらして一部重ねる
// near_first = true なら 赤→青 の順に並べる (深度テストが無いと、後に描いた青が重なり部分を覆う)
QuadList make_overlapping_quads(float size, float gap, bool near_first);

// 交差する2枚: 赤 = XY 平面、緑 = Y軸回りに45度傾けた面 (赤→緑 の順)
// 深度テストが効けば緑の手前半分だけが赤の上に見え、効かなければ緑が全体を覆う
QuadList make_crossed_quads(float size);

// 一辺 size の立方体。面の色: 手前(-z)=赤, 右(+x)=緑, 上(-y)=青, 左(-x)=マゼンタ, 下(+y)=黄, 奥(+z)=シアン
// 並び順もこの順で、奥の面を最後に置く (深度テストもカリングも無いと奥の面が手前に見える)
QuadList make_cube(float size);

}  // namespace text3d::spike
