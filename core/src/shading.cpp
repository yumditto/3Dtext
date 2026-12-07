#include "text3d/shading.hpp"

#include <algorithm>

namespace text3d {

float lambert(Vec3 normal, Vec3 light_dir, float ambient) {
    const float a = std::clamp(ambient, 0.0f, 1.0f);
    const float diffuse = std::max(0.0f, dot(normalize(normal), -normalize(light_dir)));
    return a + (1.0f - a) * diffuse;
}

void bake_lambert(QuadList& quads, Vec3 light_dir, float ambient) {
    for (auto& v : quads) {
        const float k = lambert(v.normal, light_dir, ambient);
        v.color.r *= k;
        v.color.g *= k;
        v.color.b *= k;
    }
}

void bake_lambert_view(TriangleList& tris, const Mat3& view_rotation, Vec3 light_dir_view, float ambient) {
    // 回転行列の逆 = 転置。dot(R n, L) = dot(n, R^T L)
    bake_lambert(tris, transpose(view_rotation) * light_dir_view, ambient);
}

}  // namespace text3d
