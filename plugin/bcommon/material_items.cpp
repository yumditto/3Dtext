#include "material_items.hpp"

#include <algorithm>

namespace text3d::win {

FILTER_ITEM_SELECT::ITEM kMaterialPresetItems[] = {
    {L"金", static_cast<int>(MaterialPreset::Gold)},
    {L"銀", static_cast<int>(MaterialPreset::Silver)},
    {L"銅", static_cast<int>(MaterialPreset::Copper)},
    {L"クローム", static_cast<int>(MaterialPreset::Chrome)},
    {L"赤メタ", static_cast<int>(MaterialPreset::RedMetal)},
    {L"青メタ", static_cast<int>(MaterialPreset::BlueMetal)},
    {L"緑メタ", static_cast<int>(MaterialPreset::GreenMetal)},
    {L"ピンクゴールド", static_cast<int>(MaterialPreset::PinkGold)},
    {L"白 (非金属)", static_cast<int>(MaterialPreset::WhitePlastic)},
    {L"黒 (非金属)", static_cast<int>(MaterialPreset::BlackPlastic)},
    {L"クリスタル", static_cast<int>(MaterialPreset::Crystal)},
    {L"ダイヤ", static_cast<int>(MaterialPreset::Diamond)},
    {nullptr, 0},
};

PbrMaterial material_from_item(int preset, double roughness_percent) {
    const int index = std::clamp(preset, 0, kMaterialPresetCount - 1);
    PbrMaterial m = preset_material(static_cast<MaterialPreset>(index));
    m.roughness = std::clamp(m.roughness * static_cast<float>(roughness_percent / 100.0), 0.0f, 1.0f);
    return m;
}

Vec3 color_item_to_linear(const FILTER_ITEM_COLOR& item) {
    const auto& v = item.value;
    return srgb_to_linear(Vec3{static_cast<float>(v.r) / 255.0f, static_cast<float>(v.g) / 255.0f,
                               static_cast<float>(v.b) / 255.0f});
}

}  // namespace text3d::win
