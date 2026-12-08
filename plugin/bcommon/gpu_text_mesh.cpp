#include "gpu_text_mesh.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iterator>

#include "../text3d/dwrite_glyph_source.hpp"
#include "text3d/render_order.hpp"
#include "text3d/text_mesh.hpp"

using Microsoft::WRL::ComPtr;

namespace text3d::win {

namespace {

std::u16string to_u16(const std::wstring& s) {
    std::u16string out;
    out.reserve(s.size());
    for (wchar_t c : s) out.push_back(static_cast<char16_t>(c));
    return out;
}

}  // namespace

std::wstring GpuTextParams::key() const {
    wchar_t buf[256];
    std::swprintf(buf, std::size(buf), L"%.4f|%.4f|%.4f|%.4f|%d|%d|%d|%.4f|%.4f|%d|", static_cast<double>(size),
                  static_cast<double>(depth), static_cast<double>(bevel_width), static_cast<double>(bevel_depth),
                  bevel_segments, static_cast<int>(bevel_profile), static_cast<int>(bevel_sides),
                  static_cast<double>(letter_spacing), static_cast<double>(line_spacing), static_cast<int>(align));
    std::wstring k = buf;
    for (const auto& b : borders) {
        std::swprintf(buf, std::size(buf), L"B%.4f|%.4f|%.4f|%d|%d|%d|%.4f|%.4f|%d|", static_cast<double>(b.width),
                      static_cast<double>(b.thickness), static_cast<double>(b.step_back), static_cast<int>(b.join),
                      static_cast<int>(b.bevel.sides), static_cast<int>(b.bevel.profile),
                      static_cast<double>(b.bevel.width), static_cast<double>(b.bevel.depth), b.bevel.segments);
        k += buf;
    }
    if (borders_per_glyph) k += L"G|";
    std::swprintf(buf, std::size(buf), L"T%.4f|", static_cast<double>(curve_tolerance));
    k += buf;
    return k + font + L'\x1f' + text;
}

GpuTextMesh build_gpu_text_mesh(EDIT_SECTION* edit, IDWriteFactory2* factory, const GpuTextParams& params,
                                TextMeshCache* cache) {
    const auto t0 = std::chrono::steady_clock::now();
    GpuTextMesh out;

    IDWriteFont* host_font = (edit && edit->get_font) ? edit->get_font(params.font.c_str()) : nullptr;
    ComPtr<IDWriteFont> system_font;
    IDWriteFont* font = host_font;
    if (!font) {
        system_font = find_system_font(factory, params.font.c_str());
        font = system_font.Get();
    }
    out.host_font = host_font != nullptr;
    if (!font) return out;

    // 曲線の許容誤差 (「ベベルの精度」で決まる。標準は text3d.auf2 の既定値と同じ 0.25px)
    const float tolerance = std::isfinite(params.curve_tolerance) ? std::clamp(params.curve_tolerance, 0.01f, 10.0f) : 0.25f;
    DWriteGlyphSource source(factory, font, params.size, tolerance);
    if (!source.valid()) return out;

    TextMeshParams mp;
    mp.layout.align = params.align;
    mp.layout.letter_spacing = params.letter_spacing;
    mp.layout.line_spacing = params.line_spacing;
    mp.extrude.depth = params.depth;
    mp.extrude.bevel.sides = params.bevel_sides;
    mp.extrude.bevel.profile = params.bevel_profile;
    mp.extrude.bevel.width = params.bevel_width;
    mp.extrude.bevel.depth = params.bevel_depth;
    mp.extrude.bevel.segments = std::clamp(params.bevel_segments, 1, kMaxBevelSegments);
    mp.borders.layers = params.borders;
    mp.borders_per_glyph = params.borders_per_glyph;

    out.text = utf16_to_utf32(to_u16(params.text));
    auto mesh = std::make_shared<TextMesh>(build_text_mesh(out.text, source, mp, cache));
    if (cache) {
        out.rebuilt_shapes = cache->rebuilt_shapes;
        out.rebuilt_bevels = cache->rebuilt_bevels;
        out.rebuilt_borders = cache->borders.rebuilt_2d;
    }
    out.vertices = to_gpu_vertices(concat_triangles(*mesh));
    out.bounds = mesh->bounds;
    out.mesh = std::move(mesh);
    out.ok = true;
    out.build_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return out;
}

}  // namespace text3d::win
