#pragma once
// 質感のプリセットを設定項目 (FILTER_ITEM_SELECT) から選ぶための共通部品
#include "aviutl2_sdk.hpp"
#include "text3d/pbr.hpp"

namespace text3d::win {

// FILTER_ITEM_SELECT 用の一覧。値は MaterialPreset の番号 (末尾は {nullptr, 0})
extern FILTER_ITEM_SELECT::ITEM kMaterialPresetItems[];

// preset: 一覧の値。roughness_percent: プリセットの粗さに掛ける倍率 (%)
PbrMaterial material_from_item(int preset, double roughness_percent);

// 色の項目 (sRGB) → リニアの色。質感に掛ける色 (tinted) に使う
Vec3 color_item_to_linear(const FILTER_ITEM_COLOR& item);

}  // namespace text3d::win
