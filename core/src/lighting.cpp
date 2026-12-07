#include "text3d/lighting.hpp"

#include <algorithm>
#include <cmath>

namespace text3d {

Vec3 shade_surface(const PbrMaterial& m, Vec3 n_in, Vec3 v_in, const EnvMips& env, const LightingParams& p) {
    Vec3 n = normalize(n_in);
    const Vec3 v = normalize(v_in);
    if (dot(n, v) < 0.0f) n = -n;

    const float rough = std::clamp(m.roughness, 0.0f, 1.0f);
    const float n_dot_v = std::max(dot(n, v), 1e-4f);
    const Vec3 r = n * (2.0f * dot(n, v)) - v;
    const Vec3 f0 = specular_f0(m);

    // 映り込み (split-sum: ぼかした環境 × 反射の強さ)
    const Vec3 env_spec = env.sample(rotate_environment_direction(r, p.env_rotation_deg), rough) * p.env_intensity;
    const Vec3 brdf = env_brdf_approx(f0, rough, n_dot_v);
    // 多重散乱の補正 (Fdez-Agüera 2019 / Filament): 粗い金属が暗くなりすぎないよう、失われる分を F0 で足し戻す
    const float e = std::max(env_brdf_approx({1, 1, 1}, rough, n_dot_v).x, 1e-3f);
    const Vec3 comp = Vec3{1, 1, 1} + f0 * (1.0f / e - 1.0f);
    Vec3 color{env_spec.x * brdf.x * comp.x, env_spec.y * brdf.y * comp.y, env_spec.z * brdf.z * comp.z};

    // キーライトの GGX ハイライト (遮蔽項は 1/4 で近似)
    const Vec3 l = normalize(p.key_dir);
    const float n_dot_l = std::max(dot(n, l), 0.0f);
    if (p.key_light > 0.0f && n_dot_l > 0.0f) {
        const Vec3 h = normalize(l + v);
        const float n_dot_h = std::max(dot(n, h), 0.0f);
        const float v_dot_h = std::max(dot(v, h), 0.0f);
        const float fw = std::pow(1.0f - v_dot_h, 5.0f);
        const Vec3 f = f0 + (Vec3{1, 1, 1} - f0) * fw;
        const float d = std::min(ggx_distribution(n_dot_h, rough), 1000.0f);
        color = color + f * (d * 0.25f * n_dot_l * p.key_light);
    }

    // 拡散 (非金属のみ)。周囲の光は一番ぼかしたレベルで近似する
    const Vec3 diff = diffuse_color(m);
    if (diff.x > 0.0f || diff.y > 0.0f || diff.z > 0.0f) {
        const Vec3 ambient = env.sample(rotate_environment_direction(n, p.env_rotation_deg), 1.0f) * p.env_intensity;
        const Vec3 light = ambient + Vec3{1, 1, 1} * (n_dot_l * p.key_light);
        color = color + Vec3{diff.x * light.x, diff.y * light.y, diff.z * light.z};
    }
    // 発光 (光を受けなくても見える明るさ)
    color = color + m.emission;
    return color * p.exposure;
}

}  // namespace text3d
