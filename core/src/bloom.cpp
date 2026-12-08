#include "text3d/bloom.hpp"

#include <algorithm>
#include <cmath>

namespace text3d {

namespace {

Vec4 add(Vec4 a, Vec4 b) { return {a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w}; }
Vec4 scale(Vec4 a, float s) { return {a.x * s, a.y * s, a.z * s, a.w * s}; }
Vec4 lerp(Vec4 a, Vec4 b, float t) { return add(scale(a, 1.0f - t), scale(b, t)); }

}  // namespace

int bloom_level_count(int width, int height, int max_levels) {
    int levels = 1;
    int side = std::min(width, height) / 2;
    while (levels < max_levels && side / 2 >= 8) {
        side /= 2;
        ++levels;
    }
    return std::max(1, std::min(levels, std::max(1, max_levels)));
}

int bloom_level_size(int full, int level) { return std::max(1, full >> (level + 1)); }

Vec3 bloom_prefilter(Vec3 c, float threshold, float knee) {
    const float br = std::max({c.x, c.y, c.z});
    const float k = std::max(threshold * std::clamp(knee, 0.0f, 1.0f), 1e-5f);
    float rq = std::clamp(br - threshold + k, 0.0f, 2.0f * k);
    rq = rq * rq / (4.0f * k + 1e-5f);
    const float contrib = std::max(rq, br - threshold) / std::max(br, 1e-5f);
    return c * contrib;
}

Vec4 sample_bilinear(const HdrImage& img, float u, float v) {
    if (img.width <= 0 || img.height <= 0) return {};
    const float x = u * static_cast<float>(img.width) - 0.5f;
    const float y = v * static_cast<float>(img.height) - 0.5f;
    const float fx = std::floor(x), fy = std::floor(y);
    const float tx = x - fx, ty = y - fy;
    const auto clampi = [](int i, int n) { return std::clamp(i, 0, n - 1); };
    const int x0 = clampi(static_cast<int>(fx), img.width), x1 = clampi(static_cast<int>(fx) + 1, img.width);
    const int y0 = clampi(static_cast<int>(fy), img.height), y1 = clampi(static_cast<int>(fy) + 1, img.height);
    const Vec4 a = lerp(img.at(x0, y0), img.at(x1, y0), tx);
    const Vec4 b = lerp(img.at(x0, y1), img.at(x1, y1), tx);
    return lerp(a, b, ty);
}

HdrImage bloom_downsample(const HdrImage& src, int dst_w, int dst_h) {
    HdrImage dst(dst_w, dst_h);
    const float ox = 1.0f / static_cast<float>(src.width), oy = 1.0f / static_cast<float>(src.height);
    for (int y = 0; y < dst_h; ++y) {
        for (int x = 0; x < dst_w; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(dst_w);
            const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(dst_h);
            Vec4 s = scale(sample_bilinear(src, u, v), 4.0f);
            s = add(s, sample_bilinear(src, u - ox, v - oy));
            s = add(s, sample_bilinear(src, u + ox, v - oy));
            s = add(s, sample_bilinear(src, u - ox, v + oy));
            s = add(s, sample_bilinear(src, u + ox, v + oy));
            dst.at(x, y) = scale(s, 1.0f / 8.0f);
        }
    }
    return dst;
}

HdrImage bloom_upsample(const HdrImage& src, int dst_w, int dst_h) {
    HdrImage dst(dst_w, dst_h);
    const float hx = 0.5f / static_cast<float>(src.width), hy = 0.5f / static_cast<float>(src.height);
    for (int y = 0; y < dst_h; ++y) {
        for (int x = 0; x < dst_w; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(dst_w);
            const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(dst_h);
            Vec4 s = sample_bilinear(src, u - 2.0f * hx, v);
            s = add(s, sample_bilinear(src, u + 2.0f * hx, v));
            s = add(s, sample_bilinear(src, u, v - 2.0f * hy));
            s = add(s, sample_bilinear(src, u, v + 2.0f * hy));
            s = add(s, scale(sample_bilinear(src, u - hx, v - hy), 2.0f));
            s = add(s, scale(sample_bilinear(src, u + hx, v - hy), 2.0f));
            s = add(s, scale(sample_bilinear(src, u - hx, v + hy), 2.0f));
            s = add(s, scale(sample_bilinear(src, u + hx, v + hy), 2.0f));
            dst.at(x, y) = scale(s, 1.0f / 12.0f);
        }
    }
    return dst;
}

HdrImage compute_bloom(const HdrImage& hdr, const BloomParams& params) {
    if (!(params.intensity > 0.0f) || hdr.width <= 0 || hdr.height <= 0) return {};
    const int levels = bloom_level_count(hdr.width, hdr.height, params.max_levels);
    std::vector<HdrImage> down;
    down.reserve(static_cast<std::size_t>(levels));
    // 1. 縮小しながら抜き出す
    HdrImage first = bloom_downsample(hdr, bloom_level_size(hdr.width, 0), bloom_level_size(hdr.height, 0));
    for (Vec4& p : first.pixels) {
        const Vec3 c = bloom_prefilter({p.x, p.y, p.z}, params.threshold, params.knee);
        p = {c.x, c.y, c.z, 0.0f};
    }
    down.push_back(std::move(first));
    // 2. 縮小
    for (int i = 1; i < levels; ++i) {
        down.push_back(bloom_downsample(down.back(), bloom_level_size(hdr.width, i), bloom_level_size(hdr.height, i)));
    }
    // 3. 拡大しながら重ねる
    const float scatter = std::clamp(params.scatter, 0.0f, 1.0f);
    HdrImage up = std::move(down.back());
    for (int i = levels - 2; i >= 0; --i) {
        const HdrImage& d = down[static_cast<std::size_t>(i)];
        HdrImage u = bloom_upsample(up, d.width, d.height);
        for (std::size_t k = 0; k < u.pixels.size(); ++k) u.pixels[k] = lerp(d.pixels[k], u.pixels[k], scatter);
        up = std::move(u);
    }
    return up;
}

Vec4 bloom_composite(Vec4 pixel, Vec3 bloom) {
    const float g = std::clamp(std::max({bloom.x, bloom.y, bloom.z}), 0.0f, 1.0f);
    return {pixel.x + bloom.x, pixel.y + bloom.y, pixel.z + bloom.z, pixel.w + g * (1.0f - pixel.w)};
}

void apply_bloom(HdrImage& hdr, const BloomParams& params) {
    const HdrImage b = compute_bloom(hdr, params);
    if (b.pixels.empty()) return;
    for (int y = 0; y < hdr.height; ++y) {
        for (int x = 0; x < hdr.width; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(hdr.width);
            const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(hdr.height);
            const Vec4 s = sample_bilinear(b, u, v);
            hdr.at(x, y) = bloom_composite(hdr.at(x, y), Vec3{s.x, s.y, s.z} * params.intensity);
        }
    }
}

}  // namespace text3d
