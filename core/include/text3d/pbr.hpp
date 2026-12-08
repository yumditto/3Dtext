#pragma once
// 3Dテキスト コア: 金属の質感 (PBR のメタリック・ラフネス方式) の材質と反射の計算式
//
// B方式のシェーダ (plugin/bcommon/shaders/scene.hlsl) はここの式をそのまま HLSL に写したもの。
// CPU の試し描き (tools/preview) と単体テストもこの実装を使うので、式を変えるときは両方を揃える。
//
// 色はすべてリニア (ガンマをかける前) の値。
#include <array>
#include <cstdint>

#include "text3d/math.hpp"
#include "text3d/mesh.hpp"

namespace text3d {

struct PbrMaterial {
    Vec3 base_color{1.0f, 1.0f, 1.0f};  // 金属では反射の色、非金属では拡散色 (リニア)
    float metallic = 1.0f;              // 0 = 非金属 (プラスチックなど), 1 = 金属
    float roughness = 0.25f;            // 0 = 鏡, 1 = つや消し
    Vec3 emission{0.0f, 0.0f, 0.0f};    // 自分で光る明るさ (リニア HDR)。ネオンの縁など。ブルームでにじむ
};

// 正面から見たときの反射率 F0。非金属は 4%、金属は base_color
Vec3 specular_f0(const PbrMaterial& m);
// 拡散の色。金属は拡散しないので 0
Vec3 diffuse_color(const PbrMaterial& m);

// 質感のプリセット。値は代表的な実測値 (金属の F0) をもとにした目安
enum class MaterialPreset : std::uint8_t {
    Gold = 0,
    Silver,
    Copper,
    Chrome,
    RedMetal,     // 赤のメタリック (遊技文字の赤メタ)
    BlueMetal,
    GreenMetal,
    PinkGold,
    WhitePlastic,
    BlackPlastic,
    Count,
};
constexpr int kMaterialPresetCount = static_cast<int>(MaterialPreset::Count);

PbrMaterial preset_material(MaterialPreset preset);

// 面の種類ごとの材質。前面側・背面側のベベルは共通
struct FaceMaterials {
    PbrMaterial front;
    PbrMaterial bevel;
    PbrMaterial side;
    PbrMaterial back;
};
const PbrMaterial& face_material(const FaceMaterials& m, FaceId face);
// GPU の定数バッファに並べる順 (0 前面, 1 ベベル, 2 側面, 3 背面)
int face_material_slot(FaceGroup group);

// 4 面とも同じ材質
FaceMaterials uniform_face_materials(const PbrMaterial& m);

// 色を掛けた材質 (tint はリニアの色。白なら元のまま)。縁取りの「色」に使う
PbrMaterial tinted(const PbrMaterial& m, Vec3 tint);

// 文字と縁取り (FaceId::layer) ごとの材質
struct MeshMaterials {
    FaceMaterials text;
    std::array<FaceMaterials, kMaxBorderLayers> borders{};
};
// layer が範囲外なら一番外側の縁のものを使う
const PbrMaterial& mesh_material(const MeshMaterials& m, FaceId face);
// GPU の定数バッファに並べる順: layer * 4 + face_material_slot(group)
inline constexpr int kMeshMaterialSlots = (kMaxBorderLayers + 1) * 4;
int mesh_material_slot(FaceId face);

// ---- 反射の式 ----

// GGX (Trowbridge-Reitz) の法線分布。a = roughness^2
float ggx_distribution(float n_dot_h, float roughness);

// 環境の映り込みの強さ (split-sum 近似の後半)。Karis "Physically Based Shading on Mobile" (2014) の近似式。
// F0 と粗さと視線の角度から、反射のフレネルと粗さによる減衰をまとめて返す
Vec3 env_brdf_approx(Vec3 f0, float roughness, float n_dot_v);

// ACES のトーンマップ (Narkowicz 2015 の近似)。HDR → 0〜1
Vec3 tonemap_aces(Vec3 c);

float srgb_to_linear(float c);
float linear_to_srgb(float c);
Vec3 srgb_to_linear(Vec3 c);

}  // namespace text3d
