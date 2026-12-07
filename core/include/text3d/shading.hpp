#pragma once
// 3Dテキスト コア: 頂点色への陰影の焼き込み (ホストの光源に頼らない場合の基準実装)
#include "text3d/mesh.hpp"

namespace text3d {

// ランバート拡散: ambient + (1 - ambient) * max(0, dot(n, -light_dir))
// light_dir は光が「進む」向き (光源から物体へ)。正規化は内部で行う
float lambert(Vec3 normal, Vec3 light_dir, float ambient);

// 各頂点の RGB に lambert() を掛ける (α はそのまま。乗算済みαのまま正しく暗くなる)
void bake_lambert(QuadList& quads, Vec3 light_dir, float ambient);

}  // namespace text3d
