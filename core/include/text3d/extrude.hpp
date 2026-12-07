#pragma once
// 3Dテキスト コア: 平面形状の押し出し (前面・背面のキャップ + 側面)
#include "text3d/mesh.hpp"
#include "text3d/tessellate.hpp"

namespace text3d {

struct ExtrudeParams {
    // 奥行き (px)。前面は z = -depth/2 (手前)、背面は z = +depth/2 (奥)。0 以下なら側面を作らない
    float depth = 0.0f;
    // 隣り合う側面の法線の角度差がこれ以下なら、境目の法線を平均して滑らかに見せる (度)
    float smooth_angle_deg = 30.0f;
    ColorRGBA front_color;
    ColorRGBA side_color;
    ColorRGBA back_color;
};

// 1 文字分の押し出し結果
struct ExtrudedGlyph {
    TriangleList walls;  // 側面
    TriangleList caps;   // 前面と背面
    Vec3 center;         // 頂点の外接直方体の中心 (並べ替え用)

    bool empty() const { return walls.empty() && caps.empty(); }
};

// shape を offset だけ平行移動して押し出す。
// 法線は外向き単位ベクトル、頂点順は SDK の規約 (表面を見て時計回り) にそろえる
ExtrudedGlyph extrude(const FlatShape& shape, const ExtrudeParams& params, Vec2 offset = {});

}  // namespace text3d
