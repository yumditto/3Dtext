#pragma once
// 3Dテキスト コア: 文字列から押し出し済みの 3D メッシュを作る
//
// 字形の取得 (DirectWrite など) は GlyphSource として外から渡す。コアは Windows に依存しない
#include <cstddef>
#include <string_view>
#include <vector>

#include "text3d/border.hpp"
#include "text3d/extrude.hpp"
#include "text3d/layout.hpp"
#include "text3d/outline.hpp"

namespace text3d {

struct GlyphData {
    float advance = 0.0f;  // 文字送り (px)
    Outline outline;       // ベースライン左端が原点のアウトライン (px)。空白なら空
};

// 字形の供給元。プラグイン層で DirectWrite を使って実装する
class GlyphSource {
public:
    virtual ~GlyphSource() = default;
    virtual FontMetrics metrics() = 0;
    // 戻り値は次に glyph() を呼ぶまで有効であればよい。
    // 未対応の文字でも nullptr は返さず、代わりの字形 (フォールバック先や .notdef) を返すこと
    virtual const GlyphData& glyph(char32_t code_point) = 0;
};

struct TextMeshParams {
    LayoutParams layout;
    ExtrudeParams extrude;
    BorderParams borders;  // 縁取り。layers が空なら作らない
    // 縁取りを文字ごとに作り、各文字 (glyphs[i]) に含める (文字アニメで文字と一緒に動かすため)。
    // false なら全文字でつながった 1 つの形 (borders)。
    // 文字ごとのときは隣の文字の縁と面が重なってちらつかないよう、奇数番目の文字の縁を kGlyphBorderParityGap だけ奥へずらす
    bool borders_per_glyph = false;
};

inline constexpr float kGlyphBorderParityGap = 0.25f;

struct TextMesh {
    // 形のある文字だけ (空白などは含まない)。center は文字そのもの (縁取りを除く) の中心
    std::vector<ExtrudedGlyph> glyphs;
    // 縁取り (内側から順、全文字でつながった 1 つの形)。頂点の face.layer に縁の番号 (1〜) が入る。
    // painter_order() (カメラなしの A方式) は縁取りを扱わない
    std::vector<ExtrudedGlyph> borders;
    Bounds bounds;                      // 全頂点の外接直方体。空なら 0
    Bounds letters_bounds;              // 文字だけ (縁取りを除く) の外接直方体。グラデーションの「文字列全体」に使う
    TextLayout layout;
    std::size_t triangle_count = 0;
    std::size_t failed_glyphs = 0;      // アウトラインはあるのに三角形分割できなかった文字の数

    bool empty() const { return glyphs.empty() && borders.empty(); }
};

// 頂点に「動かす前の位置」(rest) と文字の外接矩形を付け、letters_bounds を求める (build_text_mesh() が最後に呼ぶ)
void stamp_rest_positions(TextMesh& mesh);
TextMesh build_text_mesh(std::u32string_view text, GlyphSource& source, const TextMeshParams& params);

}  // namespace text3d
