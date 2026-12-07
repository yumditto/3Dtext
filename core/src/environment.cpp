#include "text3d/environment.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace text3d {

namespace {

constexpr float kPi = 3.14159265358979f;

float smoothstep(float e0, float e1, float x) {
    const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

Vec3 lerp(Vec3 a, Vec3 b, float t) { return a + (b - a) * t; }

// 長方形のソフトボックス: 方位 az と高さ up (どちらも -1〜1) の範囲を、ぼかし w で切り抜く
float soft_rect(float az, float up, float az0, float az1, float up0, float up1, float w) {
    return smoothstep(az0 - w, az0 + w, az) * (1.0f - smoothstep(az1 - w, az1 + w, az)) *
           smoothstep(up0 - w, up0 + w, up) * (1.0f - smoothstep(up1 - w, up1 + w, up));
}

// Hammersley 点列 (van der Corput 数列)
float radical_inverse(std::uint32_t bits) {
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return static_cast<float>(bits) * 2.3283064365386963e-10f;
}

// N を z 軸とした局所座標系の 2 軸
void tangent_frame(Vec3 n, Vec3& t, Vec3& b) {
    const Vec3 up = std::fabs(n.z) < 0.999f ? Vec3{0, 0, 1} : Vec3{1, 0, 0};
    t = normalize(cross(up, n));
    b = cross(n, t);
}

struct LobeSample {
    Vec3 h;     // 局所座標の半ベクトル (z = 法線)
    float mip;  // 読むピラミッドのレベル
};

}  // namespace

Vec3 EnvImage::sample_uv(float u, float v) const {
    if (texels.empty()) return {};
    const float fx = u * static_cast<float>(width) - 0.5f;
    const float fy = std::clamp(v * static_cast<float>(height) - 0.5f, 0.0f, static_cast<float>(height - 1));
    const float x0f = std::floor(fx);
    const float y0f = std::floor(fy);
    const float tx = fx - x0f;
    const float ty = fy - y0f;
    auto wrap = [this](int x) { return ((x % width) + width) % width; };
    const int x0 = wrap(static_cast<int>(x0f));
    const int x1 = wrap(static_cast<int>(x0f) + 1);
    const int y0 = static_cast<int>(y0f);
    const int y1 = std::min(y0 + 1, height - 1);
    const Vec3 top = lerp(at(x0, y0), at(x1, y0), tx);
    const Vec3 bottom = lerp(at(x0, y1), at(x1, y1), tx);
    return lerp(top, bottom, ty);
}

Vec3 EnvImage::sample(Vec3 dir) const {
    const Vec2 uv = direction_to_equirect(dir);
    return sample_uv(uv.x, uv.y);
}

Vec2 direction_to_equirect(Vec3 dir) {
    const Vec3 d = normalize(dir);
    const float up = std::clamp(-d.y, -1.0f, 1.0f);
    const float az = std::atan2(d.x, -d.z);  // 0 = 視点の方向、+ = 右
    return {az / (2.0f * kPi) + 0.5f, std::acos(up) / kPi};
}

Vec3 equirect_to_direction(float u, float v) {
    const float az = (u - 0.5f) * 2.0f * kPi;
    const float th = v * kPi;
    const float r = std::sin(th);
    return {r * std::sin(az), -std::cos(th), -r * std::cos(az)};
}

Vec3 rotate_environment_direction(Vec3 d, float degrees) {
    const float rad = degrees_to_radians(degrees);
    const float s = std::sin(rad);
    const float c = std::cos(rad);
    return {c * d.x + s * d.z, d.y, -s * d.x + c * d.z};
}

Vec3 studio_radiance(Vec3 dir) {
    const Vec3 d = normalize(dir);
    const float up = -d.y;                           // +1 = 真上
    const float az = std::atan2(d.x, -d.z) / kPi;  // 0 = 視点の方向、±1 = 奥
    const float w = 0.015f;

    // 空: 地平線から上へ暗くなるグラデーションに、横長の明るい帯を 2 本重ねる。
    // 平らな前面や上を向いた面に、明るい帯と暗いすき間が交互に映り込む (クロームらしい縞)
    Vec3 sky = lerp(Vec3{0.80f, 0.74f, 0.66f}, Vec3{0.05f, 0.055f, 0.07f}, smoothstep(0.0f, 0.30f, up));
    sky = sky + Vec3{2.2f, 2.15f, 2.05f} * soft_rect(0.0f, up, -1.0f, 1.0f, 0.12f, 0.24f, 0.02f);
    sky = sky + Vec3{1.2f, 1.2f, 1.25f} * soft_rect(0.0f, up, -1.0f, 1.0f, 0.38f, 0.50f, 0.03f);
    // 地面: 地平線のすぐ下は暗い帯、少し下で明るい床、さらに下でまた暗くなる
    const float g = -up;
    const Vec3 ground = Vec3{0.012f, 0.011f, 0.010f} +
                        Vec3{0.40f, 0.36f, 0.31f} * (smoothstep(0.10f, 0.28f, g) * (1.0f - smoothstep(0.45f, 0.95f, g)));
    Vec3 col = lerp(ground, sky, smoothstep(-w, w, up));

    // 真上の大きなソフトボックス
    col = col + Vec3{1, 1, 1} * (5.0f * smoothstep(0.80f - w, 0.80f + w, up));
    // 左右の縦長ストリップライト (側面とベベルに鋭い線を入れる)
    col = col + Vec3{1, 1, 1} * (9.0f * soft_rect(az, up, -0.58f, -0.50f, -0.30f, 0.80f, w));
    col = col + Vec3{1, 1, 1} * (9.0f * soft_rect(az, up, 0.50f, 0.58f, -0.30f, 0.80f, w));
    // 斜め上手前の小さなソフトボックス (ベベルの角に光の点を作る)
    col = col + Vec3{1, 1, 1} * (6.0f * soft_rect(az, up, -0.30f, -0.18f, 0.35f, 0.55f, w));
    // 奥の弱い逆光
    col = col + Vec3{0.9f, 0.95f, 1.0f} * (1.5f * soft_rect(std::fabs(az), up, 0.80f, 1.1f, 0.0f, 0.45f, w + 0.1f));
    // 全体の明るさ: 露出 1.0・ACES のトーンマップで、金が白飛びせず色が残る程度にそろえる
    return col * 0.45f;
}

EnvImage make_studio_environment(int width) {
    EnvImage img;
    img.width = std::max(2, width & ~1);
    img.height = img.width / 2;
    img.texels.resize(static_cast<size_t>(img.width) * static_cast<size_t>(img.height));
    for (int y = 0; y < img.height; ++y) {
        for (int x = 0; x < img.width; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(img.width);
            const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(img.height);
            img.texels[static_cast<size_t>(y) * static_cast<size_t>(img.width) + static_cast<size_t>(x)] =
                studio_radiance(equirect_to_direction(u, v));
        }
    }
    return img;
}

EnvImage downsample(const EnvImage& src) {
    EnvImage dst;
    dst.width = std::max(1, src.width / 2);
    dst.height = std::max(1, src.height / 2);
    dst.texels.resize(static_cast<size_t>(dst.width) * static_cast<size_t>(dst.height));
    for (int y = 0; y < dst.height; ++y) {
        const int y0 = std::min(2 * y, src.height - 1);
        const int y1 = std::min(2 * y + 1, src.height - 1);
        for (int x = 0; x < dst.width; ++x) {
            const int x0 = std::min(2 * x, src.width - 1);
            const int x1 = std::min(2 * x + 1, src.width - 1);
            dst.texels[static_cast<size_t>(y) * static_cast<size_t>(dst.width) + static_cast<size_t>(x)] =
                (src.at(x0, y0) + src.at(x1, y0) + src.at(x0, y1) + src.at(x1, y1)) * 0.25f;
        }
    }
    return dst;
}

float EnvMips::level_for_roughness(float roughness) const {
    if (levels.size() < 2) return 0.0f;
    return std::clamp(roughness, 0.0f, 1.0f) * static_cast<float>(levels.size() - 1);
}

Vec3 EnvMips::sample(Vec3 dir, float roughness) const {
    if (levels.empty()) return {};
    const Vec2 uv = direction_to_equirect(dir);
    const float lv = level_for_roughness(roughness);
    const int l0 = static_cast<int>(std::floor(lv));
    const int l1 = std::min(l0 + 1, static_cast<int>(levels.size()) - 1);
    const float t = lv - static_cast<float>(l0);
    const Vec3 a = levels[static_cast<size_t>(l0)].sample_uv(uv.x, uv.y);
    if (t <= 0.0f || l1 == l0) return a;
    return lerp(a, levels[static_cast<size_t>(l1)].sample_uv(uv.x, uv.y), t);
}

EnvMips prefilter_environment(const EnvImage& src, int levels, int samples) {
    EnvMips out;
    if (src.empty()) return out;
    levels = std::max(2, levels);
    while (levels > 2 && ((src.width >> (levels - 1)) < 4 || (src.width % (1 << (levels - 1))) != 0)) --levels;
    samples = std::max(1, samples);

    // 読み出し用のピラミッド (サンプルが粗いほど縮小した画像から読み、ちらつきを抑える)
    std::vector<EnvImage> pyramid{src};
    while (pyramid.back().width > 4 && pyramid.back().height > 2) pyramid.push_back(downsample(pyramid.back()));
    auto read_pyramid = [&pyramid](float u, float v, float mip) {
        mip = std::clamp(mip, 0.0f, static_cast<float>(pyramid.size() - 1));
        const int m0 = static_cast<int>(std::floor(mip));
        const int m1 = std::min(m0 + 1, static_cast<int>(pyramid.size()) - 1);
        const float t = mip - static_cast<float>(m0);
        const Vec3 a = pyramid[static_cast<size_t>(m0)].sample_uv(u, v);
        if (t <= 0.0f || m1 == m0) return a;
        return lerp(a, pyramid[static_cast<size_t>(m1)].sample_uv(u, v), t);
    };
    const float texel_solid_angle = 4.0f * kPi / (static_cast<float>(src.width) * static_cast<float>(src.height));

    out.levels.reserve(static_cast<size_t>(levels));
    out.levels.push_back(src);
    for (int level = 1; level < levels; ++level) {
        const float roughness = static_cast<float>(level) / static_cast<float>(levels - 1);
        const float a = std::max(roughness * roughness, 0.002f);

        // 局所座標での GGX サンプル (法線 = 視線 = 反射 の近似) と読むレベル
        std::vector<LobeSample> lobe;
        // 鋭いレベルは画素が多くローブが狭いので、少ないサンプルで足りる (読むレベルを上げてちらつきを抑える)
        const int count = std::max(8, std::min(samples, samples * level / 3));
        lobe.reserve(static_cast<size_t>(count));
        for (int i = 0; i < count; ++i) {
            const float e1 = (static_cast<float>(i) + 0.5f) / static_cast<float>(count);
            const float e2 = radical_inverse(static_cast<std::uint32_t>(i));
            const float phi = 2.0f * kPi * e2;
            const float cos_t = std::sqrt((1.0f - e1) / (1.0f + (a * a - 1.0f) * e1));
            const float sin_t = std::sqrt(std::max(0.0f, 1.0f - cos_t * cos_t));
            const Vec3 h{sin_t * std::cos(phi), sin_t * std::sin(phi), cos_t};
            // pdf (反射方向の立体角あたり) = D(h) * cos / (4 * cos) = D / 4
            const float a2 = a * a;
            const float dd = cos_t * cos_t * (a2 - 1.0f) + 1.0f;
            const float pdf = a2 / (kPi * dd * dd) * 0.25f;
            const float sample_solid_angle = 1.0f / (static_cast<float>(count) * pdf + 1e-6f);
            lobe.push_back({h, std::max(0.0f, 0.5f * std::log2(sample_solid_angle / texel_solid_angle) + 1.0f)});
        }

        EnvImage img;
        img.width = src.width >> level;
        img.height = std::max(1, src.height >> level);
        img.texels.resize(static_cast<size_t>(img.width) * static_cast<size_t>(img.height));
        for (int y = 0; y < img.height; ++y) {
            for (int x = 0; x < img.width; ++x) {
                const Vec3 n = equirect_to_direction((static_cast<float>(x) + 0.5f) / static_cast<float>(img.width),
                                                     (static_cast<float>(y) + 0.5f) / static_cast<float>(img.height));
                Vec3 t, b;
                tangent_frame(n, t, b);
                Vec3 sum{};
                float weight = 0.0f;
                for (const LobeSample& s : lobe) {
                    const Vec3 h = t * s.h.x + b * s.h.y + n * s.h.z;
                    const float n_dot_h = s.h.z;
                    const Vec3 l = h * (2.0f * n_dot_h) - n;
                    const float n_dot_l = dot(n, l);
                    if (n_dot_l <= 0.0f) continue;
                    const Vec2 uv = direction_to_equirect(l);
                    sum = sum + read_pyramid(uv.x, uv.y, s.mip) * n_dot_l;
                    weight += n_dot_l;
                }
                img.texels[static_cast<size_t>(y) * static_cast<size_t>(img.width) + static_cast<size_t>(x)] =
                    weight > 0.0f ? sum * (1.0f / weight) : Vec3{};
            }
        }
        out.levels.push_back(std::move(img));
    }
    return out;
}

}  // namespace text3d
