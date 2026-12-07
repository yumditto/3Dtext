#pragma once
// 3Dテキスト コア: 平面形状の押し出し (前面・背面のキャップ + 側面 + ベベル)
#include "text3d/bevel.hpp"
#include "text3d/mesh.hpp"
#include "text3d/tessellate.hpp"

namespace text3d {

struct ExtrudeParams {
    // 奥行き (px)。前面は z = -depth/2 (手前)、背面は z = +depth/2 (奥)。0 以下なら側面を作らない
    float depth = 0.0f;
    // 隣り合う面の法線の角度差がこれ以下なら、境目の法線を平均して滑らかに見せる (度)。
    // 側面と、ベベルの輪郭の角の両方に使う
    float smooth_angle_deg = 30.0f;
    // ベベル。奥行き方向の長さは奥行きの中から取る (前後両方なら各 depth/2 まで、前面だけなら depth まで)
    BevelParams bevel;
};

// 1 文字分の押し出し結果。各頂点の face に面の種類 (前面/ベベル/側面/背面) が入る。
// 色は付けない (白のまま)。描く直前に apply_face_colors() で付ける
struct ExtrudedGlyph {
    TriangleList walls;  // 側面とベベル (視点によって奥行きの順が変わる面)
    TriangleList caps;   // 前面と背面 (平面)
    Vec3 center;         // 頂点の外接直方体の中心 (並べ替え用)

    bool empty() const { return walls.empty() && caps.empty(); }
};

// params.bevel の 2D 部分 (段ごとの輪郭と帯) を作る。文字ごとにキャッシュして extrude() に渡す。
// ベベルなし・幅 0 のときは空を返す
BevelShape prepare_bevel(const FlatShape& shape, const ExtrudeParams& params);

// shape を offset だけ平行移動して押し出す。bevel は prepare_bevel(shape, params) の結果。
// 法線は外向き単位ベクトル、頂点順は SDK の規約 (表面を見て時計回り) にそろえる
ExtrudedGlyph extrude(const FlatShape& shape, const BevelShape& bevel, const ExtrudeParams& params, Vec2 offset = {});

// prepare_bevel() も中で行う版
ExtrudedGlyph extrude(const FlatShape& shape, const ExtrudeParams& params, Vec2 offset = {});

}  // namespace text3d
