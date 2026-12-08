#include "text3d/pbr.hpp"

#include <algorithm>
#include <cmath>

namespace text3d {

namespace {

constexpr float kPi = 3.14159265358979f;

float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }

Vec3 lerp(Vec3 a, Vec3 b, float t) { return a + (b - a) * t; }

}  // namespace

float dielectric_f0(float ior) {
    const float i = std::isfinite(ior) ? std::clamp(ior, 1.0f, 4.0f) : 1.5f;
    const float r = (i - 1.0f) / (i + 1.0f);
    return r * r;
}

Vec3 specular_f0(const PbrMaterial& m) {
    const float d = dielectric_f0(m.ior);
    return lerp(Vec3{d, d, d}, m.base_color, clamp01(m.metallic));
}

Vec3 diffuse_color(const PbrMaterial& m) {
    return m.base_color * ((1.0f - clamp01(m.metallic)) * (1.0f - clamp01(m.transmission)));
}

TransmissionTerms transmission_terms(const PbrMaterial& m, Vec3 n, Vec3 v) {
    TransmissionTerms out;
    const float trans = clamp01(m.transmission) * (1.0f - clamp01(m.metallic));
    if (trans <= 0.0f) return out;
    const float ior = std::isfinite(m.ior) ? std::clamp(m.ior, 1.0f, 4.0f) : 1.5f;
    const float f0 = dielectric_f0(ior);
    const float n_dot_v = std::clamp(dot(n, v), 0.0f, 1.0f);
    const float fresnel = f0 + (1.0f - f0) * std::pow(1.0f - n_dot_v, 5.0f);
    const Vec3 t = refract_into(v, n, 1.0f / ior);
    const float bend = length(t + v);
    const float b = clamp01((bend - kCrystalBendStart) / (kCrystalBendFull - kCrystalBendStart));
    const float see = clamp01(m.see_through) * (1.0f - b * b * (3.0f - 2.0f * b));
    const float pass = trans * (1.0f - fresnel);
    out.env_weight = pass * (1.0f - see);
    out.coverage = 1.0f - pass * see;
    return out;
}

Vec3 refract_into(Vec3 v, Vec3 n, float eta) {
    // 入射の向き i = -v。GLSL/HLSL の refract(i, n, eta) と同じ式
    const float cos_i = dot(n, v);
    const float k = 1.0f - eta * eta * (1.0f - cos_i * cos_i);
    if (k < 0.0f) return -v;
    return normalize(v * -eta + n * (eta * cos_i - std::sqrt(k)));
}

PbrMaterial preset_material(MaterialPreset preset) {
    // 金属の F0 (リニア) は Hoffman "Physics and Math of Shading" (SIGGRAPH 2015) などの表に近い値
    switch (preset) {
        case MaterialPreset::Gold:
            return {{1.000f, 0.766f, 0.336f}, 1.0f, 0.18f};
        case MaterialPreset::Silver:
            return {{0.972f, 0.960f, 0.915f}, 1.0f, 0.15f};
        case MaterialPreset::Copper:
            return {{0.955f, 0.638f, 0.538f}, 1.0f, 0.22f};
        case MaterialPreset::Chrome:
            return {{0.550f, 0.556f, 0.554f}, 1.0f, 0.05f};
        case MaterialPreset::RedMetal:
            return {{0.900f, 0.060f, 0.045f}, 1.0f, 0.20f};
        case MaterialPreset::BlueMetal:
            return {{0.080f, 0.300f, 0.950f}, 1.0f, 0.20f};
        case MaterialPreset::GreenMetal:
            return {{0.120f, 0.800f, 0.180f}, 1.0f, 0.20f};
        case MaterialPreset::PinkGold:
            return {{0.980f, 0.600f, 0.560f}, 1.0f, 0.18f};
        case MaterialPreset::WhitePlastic:
            return {{0.800f, 0.800f, 0.800f}, 0.0f, 0.30f};
        case MaterialPreset::BlackPlastic:
            return {{0.020f, 0.020f, 0.020f}, 0.0f, 0.25f};
        case MaterialPreset::Crystal:
            return {{0.960f, 0.980f, 1.000f}, 0.0f, 0.03f, {}, 1.0f, 1.55f, 0.02f, 0.85f};
        case MaterialPreset::Diamond:
            return {{1.000f, 1.000f, 1.000f}, 0.0f, 0.01f, {}, 1.0f, 2.42f, 0.05f, 0.7f};
        case MaterialPreset::Count:
            break;
    }
    return {};
}

int face_material_slot(FaceGroup group) {
    switch (group) {
        case FaceGroup::Front:
            return 0;
        case FaceGroup::FrontBevel:
        case FaceGroup::BackBevel:
            return 1;
        case FaceGroup::Side:
            return 2;
        case FaceGroup::Back:
            return 3;
    }
    return 0;
}

const PbrMaterial& face_material(const FaceMaterials& m, FaceId face) {
    switch (face_material_slot(face.group)) {
        case 1:
            return m.bevel;
        case 2:
            return m.side;
        case 3:
            return m.back;
        default:
            return m.front;
    }
}

float ggx_distribution(float n_dot_h, float roughness) {
    const float a = std::max(roughness * roughness, 0.002f);
    const float a2 = a * a;
    const float d = n_dot_h * n_dot_h * (a2 - 1.0f) + 1.0f;
    return a2 / (kPi * d * d);
}

Vec3 env_brdf_approx(Vec3 f0, float roughness, float n_dot_v) {
    // r = roughness * c0 + c1。c0 = (-1, -0.0275, -0.572, 0.022), c1 = (1, 0.0425, 1.04, -0.04)
    const float r0 = roughness * -1.0f + 1.0f;
    const float r1 = roughness * -0.0275f + 0.0425f;
    const float r2 = roughness * -0.572f + 1.04f;
    const float r3 = roughness * 0.022f - 0.04f;
    const float a004 = std::min(r0 * r0, std::exp2(-9.28f * n_dot_v)) * r0 + r1;
    const float scale = a004 * -1.04f + r2;
    const float bias = a004 * 1.04f + r3;
    return f0 * scale + Vec3{bias, bias, bias};
}

Vec3 tonemap_aces(Vec3 c) {
    auto f = [](float x) {
        x = std::max(x, 0.0f);
        return clamp01((x * (2.51f * x + 0.03f)) / (x * (2.43f * x + 0.59f) + 0.14f));
    };
    return {f(c.x), f(c.y), f(c.z)};
}

float srgb_to_linear(float c) {
    c = clamp01(c);
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

float linear_to_srgb(float c) {
    c = clamp01(c);
    return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}

Vec3 srgb_to_linear(Vec3 c) { return {srgb_to_linear(c.x), srgb_to_linear(c.y), srgb_to_linear(c.z)}; }

FaceMaterials uniform_face_materials(const PbrMaterial& m) { return {m, m, m, m}; }

PbrMaterial tinted(const PbrMaterial& m, Vec3 tint) {
    PbrMaterial out = m;
    out.base_color = {m.base_color.x * tint.x, m.base_color.y * tint.y, m.base_color.z * tint.z};
    return out;
}

const PbrMaterial& mesh_material(const MeshMaterials& m, FaceId face) {
    if (face.layer == 0) return face_material(m.text, face);
    const int i = std::min<int>(face.layer, kMaxBorderLayers) - 1;
    return face_material(m.borders[static_cast<size_t>(i)], face);
}

int mesh_material_slot(FaceId face) {
    return std::min<int>(face.layer, kMaxBorderLayers) * 4 + face_material_slot(face.group);
}

}  // namespace text3d
