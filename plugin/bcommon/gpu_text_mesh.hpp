#pragma once
// B方式共通: 文字列 → (DirectWrite) → core の押し出し・ベベル → GPU 頂点
//
// フォントは本体の get_font() (EDIT_SECTION) で探し、無ければシステムのフォントから探す (text3d.auf2 と同じ順)。
#include "aviutl2_sdk.hpp"

#include <dwrite_2.h>

#include <memory>
#include <string>
#include <vector>

#include "d3d_renderer.hpp"
#include "text3d/bevel.hpp"
#include "text3d/border.hpp"
#include "text3d/layout.hpp"
#include "text3d/mesh.hpp"
#include "text3d/text_mesh.hpp"

namespace text3d::win {

struct GpuTextParams {
    std::wstring text;
    std::wstring font;
    float size = 100.0f;
    float depth = 30.0f;
    float bevel_width = 4.0f;
    float bevel_depth = 4.0f;
    int bevel_segments = 4;
    BevelProfile bevel_profile = BevelProfile::Round;
    BevelSides bevel_sides = BevelSides::Front;
    float letter_spacing = 0.0f;
    float line_spacing = 0.0f;
    Align align = Align::Center;
    std::vector<BorderLayerParams> borders;  // 縁取り (内側から順)
    bool borders_per_glyph = false;          // 縁取りを文字ごとに作る (文字アニメ用)
    float curve_tolerance = 0.25f;           // 文字の曲線を折れ線にするときの最大のずれ (px)

    // 形が変わったかどうかの比較用
    std::wstring key() const;
};

struct GpuTextMesh {
    std::vector<GpuVertex> vertices;
    // 文字アニメで文字ごとに動かすための元のメッシュと、それを作った文字列 (コードポイント列)
    std::shared_ptr<const TextMesh> mesh;
    std::u32string text;
    Bounds bounds;
    bool host_font = false;  // get_font() で見つかったか
    bool ok = false;
    double build_ms = 0.0;
    // 作り置き (cache) を渡したとき、作り直した数 (ログ用)
    int rebuilt_shapes = 0;   // 文字の三角形分割
    int rebuilt_bevels = 0;   // 文字のベベルの 2D
    int rebuilt_borders = 0;  // 縁取りの 2D (外形・ベベル)
};

// edit が nullptr ならシステムのフォントだけで探す。
// cache を渡すと、前回から変わっていない文字の形・ベベル・縁取りを使い回す (項目を動かしている間を軽くする)
GpuTextMesh build_gpu_text_mesh(EDIT_SECTION* edit, IDWriteFactory2* factory, const GpuTextParams& params,
                                TextMeshCache* cache = nullptr);

}  // namespace text3d::win
