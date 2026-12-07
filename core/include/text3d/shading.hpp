#pragma once
// 3Dテキスト コア: 頂点色への陰影の焼き込み (ホストの光源に頼らない場合の基準実装)
#include "text3d/mesh.hpp"

namespace text3d {

// ランバート拡散: ambient + (1 - ambient) * max(0, dot(n, -light_dir))
// light_dir は光が「進む」向き (光源から物体へ)。正規化は内部で行う
float lambert(Vec3 normal, Vec3 light_dir, float ambient);

// 各頂点の RGB に lambert() を掛ける (α はそのまま。乗算済みαのまま正しく暗くなる)
void bake_lambert(QuadList& quads, Vec3 light_dir, float ambient);

// 視点座標で決めた光の向きで焼き込む (オブジェクトが回っても光は画面に対して固定)。
// view_rotation: オブジェクト座標 → 視点座標の回転。light_dir_view: 視点座標での光の進む向き
void bake_lambert_view(TriangleList& tris, const Mat3& view_rotation, Vec3 light_dir_view, float ambient);

}  // namespace text3d
