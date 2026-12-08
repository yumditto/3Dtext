#include "text3d/outer_glow.hpp"

#include <algorithm>
#include <cmath>

namespace text3d {

float outer_glow_width_px(const OuterGlowParams& params, int image_height) {
    const float w = std::isfinite(params.width) ? params.width : 0.0f;
    return std::clamp(w * static_cast<float>(std::max(image_height, 0)), 0.0f, static_cast<float>(kMaxOuterGlowWidth));
}

int outer_glow_first_step(float width_px) {
    int step = 1;
    while (static_cast<float>(step) < width_px && step < kMaxOuterGlowWidth) step *= 2;
    return step;
}

std::vector<Vec2f> outer_glow_seeds(const HdrImage& hdr, float width_px) {
    const int w = hdr.width, h = hdr.height;
    std::vector<Vec2f> cur(static_cast<size_t>(w) * static_cast<size_t>(h), Vec2f{kNoSeed, kNoSeed});
    if (w <= 0 || h <= 0) return cur;
    // 最初: 形の中の画素は自分自身
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            if (hdr.at(x, y).w >= kOuterGlowSeedAlpha) {
                cur[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)] =
                    Vec2f{static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f};
            }
        }
    }
    std::vector<Vec2f> next(cur.size());
    for (int step = outer_glow_first_step(width_px); step >= 1; step /= 2) {
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const float px = static_cast<float>(x) + 0.5f, py = static_cast<float>(y) + 0.5f;
                Vec2f best{kNoSeed, kNoSeed};
                float best_d = 1.0e30f;
                for (int dy = -1; dy <= 1; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int qx = x + dx * step, qy = y + dy * step;
                        if (qx < 0 || qy < 0 || qx >= w || qy >= h) continue;
                        const Vec2f s = cur[static_cast<size_t>(qy) * static_cast<size_t>(w) + static_cast<size_t>(qx)];
                        if (s.x <= kNoSeed * 0.5f) continue;
                        const float ex = s.x - px, ey = s.y - py;
                        const float d = ex * ex + ey * ey;
                        if (d < best_d) {
                            best_d = d;
                            best = s;
                        }
                    }
                }
                next[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)] = best;
            }
        }
        std::swap(cur, next);
    }
    return cur;
}

float outer_glow_profile(float d, float width_px, float softness) {
    if (!(width_px > 0.0f)) return 0.0f;
    const float inner = width_px * (1.0f - std::clamp(softness, 0.0f, 1.0f));
    const float t = std::clamp((d - inner) / std::max(width_px - inner, 1e-3f), 0.0f, 1.0f);
    return 1.0f - t * t * (3.0f - 2.0f * t);
}

void apply_outer_glow(HdrImage& hdr, const OuterGlowParams& params) {
    if (!(params.intensity > 0.0f)) return;
    const float width_px = outer_glow_width_px(params, hdr.height);
    if (!(width_px > 0.0f)) return;
    const std::vector<Vec2f> seeds = outer_glow_seeds(hdr, width_px);
    const float a_gain = std::clamp(params.intensity, 0.0f, 1.0f);
    for (int y = 0; y < hdr.height; ++y) {
        for (int x = 0; x < hdr.width; ++x) {
            const Vec2f s = seeds[static_cast<size_t>(y) * static_cast<size_t>(hdr.width) + static_cast<size_t>(x)];
            if (s.x <= kNoSeed * 0.5f) continue;
            const float ex = s.x - (static_cast<float>(x) + 0.5f), ey = s.y - (static_cast<float>(y) + 0.5f);
            const float p = outer_glow_profile(std::sqrt(ex * ex + ey * ey), width_px, params.softness);
            if (p <= 0.0f) continue;
            Vec4& c = hdr.at(x, y);
            const float under = 1.0f - std::clamp(c.w, 0.0f, 1.0f);
            const Vec3 g = params.color * (params.intensity * p);
            c = {c.x + g.x * under, c.y + g.y * under, c.z + g.z * under, c.w + p * a_gain * under};
        }
    }
}

void apply_glow(HdrImage& hdr, const BloomParams& bloom, const GlintParams& glint, const OuterGlowParams& outer) {
    const HdrImage b = compute_bloom(hdr, bloom);
    const HdrImage g = compute_glint(hdr, glint);
    apply_outer_glow(hdr, outer);
    composite_glow(hdr, b, bloom.intensity, g, glint.intensity);
}

}  // namespace text3d
