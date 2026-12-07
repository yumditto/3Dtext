#pragma once
// 3Dテキスト コア: draw_poly へ渡す三角形の並べ方
//
// フェーズ0の検証で、カメラ制御なしの draw_poly には深度テストが無い (後に描いた面が上) と分かった。
// そこでカメラ制御なしのときは、裏面カリングを ON にしたうえで、次の順に並べて「奥から手前へ」描く。
//
//   1. 文字単位: 視点から見た中心の奥行きが深い文字から
//   2. 文字の中: 側面の三角形を、重心の奥行きが深いものから
//   3. 最後にその文字の前面・背面
//
// 3 が正しい理由: 押し出した文字は前面の平面より奥 (背面の平面より手前) にしか無いので、
// 視点側を向いたキャップは同じ文字のどの側面にも隠されない。視点と逆を向いたキャップはカリングで消える。
// 限界: 字形が凹んでいると側面どうしの重なりを重心の比較で誤ることがある。文字どうしが前後に
// 食い込む配置 (大きな回転 + 詰めた字間など) も誤る。そうした場合は B 方式 (自前の深度バッファ) を検討する。
#include "text3d/math.hpp"
#include "text3d/mesh.hpp"
#include "text3d/text_mesh.hpp"

namespace text3d {

// すべての三角形を文字順に連結する (深度テストが効く場合用)
TriangleList concat_triangles(const TextMesh& mesh);

// 上の規則で奥→手前に並べた三角形リストを返す。
// view_rotation: オブジェクト座標から視点座標 (x右/y下/z奥) への回転。並べ替えにだけ使い、頂点は回さない
TriangleList painter_order(const TextMesh& mesh, const Mat3& view_rotation);

}  // namespace text3d
