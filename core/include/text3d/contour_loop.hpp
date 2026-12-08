#pragma once
// 3Dテキスト コア: 輪郭に沿った位置 (一周 0 → 1)
//
// 光走査の「輪郭を一周」で、側面とベベルの頂点に「輪郭のどこにあるか」を持たせるために使う。
//   - 輪郭ごとに周の長さで割った値 (どの輪郭も同じ時間で一周する)
//   - 始まりは輪郭の一番上 (同じ高さなら一番左) の点。向きは画面上で時計回り
//     (外側の輪郭はそのまま、穴の輪郭は逆向きに数える。tessellate.hpp の向きの約束を前提にする)
//   - 1 → 0 に戻る継ぎ目をまたぐ三角形は、loop_unwrap() で値を 1 ずらしてそろえる (シェーダは小数部で測る)
#include <vector>

#include "text3d/outline.hpp"

namespace text3d {

// 輪郭の各頂点の位置 (0 以上 1 未満)。頂点が 2 個以下・周の長さ 0 なら全部 0
std::vector<float> contour_loop_positions(const Contour& c);

// value を ref から 0.5 以内になるよう ±1 ずらした値 (継ぎ目をまたぐ三角形の頂点をそろえる)
float loop_unwrap(float ref, float value);

// 輪郭の集まりの上で、点 p に一番近い所の位置 (ベベルの内側の段の頂点に使う)
class ContourLoopMap {
public:
    explicit ContourLoopMap(const std::vector<Contour>& contours);
    // 位置 (0 以上 1 未満)。perimeter に一番近い輪郭の周の長さを返す (nullptr なら返さない)
    float lookup(Vec2 p, float* perimeter = nullptr) const;
    bool empty() const { return segments_.empty(); }

private:
    struct Segment {
        Vec2 a, b;
        float ua = 0.0f, ub = 0.0f;  // 両端の位置 (ub は継ぎ目で 1 になることがある)
        float perimeter = 0.0f;
    };
    std::vector<Segment> segments_;
};

}  // namespace text3d
