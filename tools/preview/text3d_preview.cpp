// 3Dテキスト CPU 試し描き (Linux 用の開発ツール)
//
// FreeType で字形を読み、core でメッシュを作り、core の shade_surface() (GPU シェーダと同じ式) で
// 1 画素ずつ明るさを計算して画像にする。本体や GPU なしで質感の見え方を確かめるためのもの。
// 出力は PPM (P6)。--background none のときは α付きの PAM (P7) を書く。
//
// 実機の B方式 (D3D11) との違い: MSAA の代わりに縦横 N 倍で描いて縮小する / 環境マップの読み出しが
// CPU のバイリニア / 後段のトーンマップ (ACES)・ガンマ (1/2.2) は同じ式。見た目の確認用で、画素単位の一致は保証しない。
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "text3d/ambient_occlusion.hpp"
#include "text3d/bevel.hpp"
#include "text3d/bloom.hpp"
#include "text3d/camera.hpp"
#include "text3d/depth_of_field.hpp"
#include "text3d/drop_shadow.hpp"
#include "text3d/environment.hpp"
#include "text3d/gradient.hpp"
#include "text3d/letter_material.hpp"
#include "text3d/iridescence.hpp"
#include "text3d/layout.hpp"
#include "text3d/lighting.hpp"
#include "text3d/pbr.hpp"
#include "text3d/render_order.hpp"
#include "text3d/shine.hpp"
#include "text3d/side_groove.hpp"
#include "text3d/surface_pattern.hpp"
#include "text3d/text_animator.hpp"
#include "text3d/text_glow.hpp"
#include "text3d/text_mesh.hpp"

using namespace text3d;

namespace {

// ---- FreeType の字形供給元 ----

class FreeTypeGlyphSource final : public GlyphSource {
public:
    FreeTypeGlyphSource(const char* path, float size_px, float embolden_px, float tolerance)
        : size_(size_px), embolden_(embolden_px), tolerance_(tolerance) {
        if (FT_Init_FreeType(&lib_) != 0) return;
        if (FT_New_Face(lib_, path, 0, &face_) != 0) return;
        FT_Set_Pixel_Sizes(face_, 0, static_cast<FT_UInt>(std::lround(size_px)));
        ok_ = true;
    }
    ~FreeTypeGlyphSource() override {
        if (face_) FT_Done_Face(face_);
        if (lib_) FT_Done_FreeType(lib_);
    }
    bool ok() const { return ok_; }

    FontMetrics metrics() override {
        FontMetrics m;
        const float scale = size_ / static_cast<float>(face_->units_per_EM);
        m.ascent = static_cast<float>(face_->ascender) * scale;
        m.descent = static_cast<float>(-face_->descender) * scale;
        m.line_gap = std::max(0.0f, static_cast<float>(face_->height) * scale - m.ascent - m.descent);
        return m;
    }

    const GlyphData& glyph(char32_t cp) override {
        auto it = cache_.find(cp);
        if (it != cache_.end()) return it->second;
        GlyphData g;
        if (FT_Load_Char(face_, cp, FT_LOAD_NO_BITMAP | FT_LOAD_NO_HINTING) == 0) {
            FT_Outline* o = &face_->glyph->outline;
            if (embolden_ > 0.0f && o->n_points > 0) FT_Outline_Embolden(o, static_cast<FT_Pos>(embolden_ * 64.0f));
            g.advance = static_cast<float>(face_->glyph->advance.x) / 64.0f + embolden_;
            OutlineBuilder b(tolerance_);
            FT_Outline_Funcs f{};
            f.move_to = [](const FT_Vector* to, void* u) {
                auto* bb = static_cast<OutlineBuilder*>(u);
                bb->close();
                bb->move_to(pt(to));
                return 0;
            };
            f.line_to = [](const FT_Vector* to, void* u) {
                static_cast<OutlineBuilder*>(u)->line_to(pt(to));
                return 0;
            };
            f.conic_to = [](const FT_Vector* c, const FT_Vector* to, void* u) {
                static_cast<OutlineBuilder*>(u)->quad_to(pt(c), pt(to));
                return 0;
            };
            f.cubic_to = [](const FT_Vector* c1, const FT_Vector* c2, const FT_Vector* to, void* u) {
                static_cast<OutlineBuilder*>(u)->cubic_to(pt(c1), pt(c2), pt(to));
                return 0;
            };
            FT_Outline_Decompose(o, &f, &b);
            b.set_fill_rule(FillRule::NonZero);
            g.outline = b.finish();
        }
        return cache_.emplace(cp, std::move(g)).first->second;
    }

private:
    static Vec2 pt(const FT_Vector* v) {  // FreeType は y 上向き → core は y 下向き
        return {static_cast<float>(v->x) / 64.0f, -static_cast<float>(v->y) / 64.0f};
    }

    FT_Library lib_ = nullptr;
    FT_Face face_ = nullptr;
    float size_;
    float embolden_;
    float tolerance_;
    bool ok_ = false;
    std::map<char32_t, GlyphData> cache_;
};

std::u32string utf8_to_utf32(const std::string& s) {
    std::u32string out;
    for (size_t i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        char32_t cp = 0;
        int n = 0;
        if (c < 0x80) { cp = c; n = 1; }
        else if ((c >> 5) == 6) { cp = c & 0x1f; n = 2; }
        else if ((c >> 4) == 14) { cp = c & 0x0f; n = 3; }
        else { cp = c & 0x07; n = 4; }
        for (int k = 1; k < n && i + static_cast<size_t>(k) < s.size(); ++k)
            cp = (cp << 6) | (static_cast<unsigned char>(s[i + static_cast<size_t>(k)]) & 0x3f);
        out.push_back(cp);
        i += static_cast<size_t>(n);
    }
    return out;
}

// ---- 設定 ----

struct Options {
    std::string text = "大当り";
    std::string font = "/usr/share/fonts/opentype/ipafont-gothic/ipag.ttf";
    float size = 220.0f;
    float embolden = 0.0f;
    float tolerance = -1.0f;  // --tolerance 曲線の許容誤差 (px)。負なら --bevel-quality から
    BevelQuality quality = BevelQuality::High;  // --bevel-quality standard|high|highest (プラグインの「ベベルの精度」)
    float depth = 40.0f;
    float bevel_width = 8.0f;
    float bevel_depth = 8.0f;
    int bevel_segments = 0;  // 0 = 自動 (プラグインの既定と同じ)
    std::string profile = "round";
    std::string front = "gold", bevel = "gold", side = "gold";
    float roughness_scale = 1.0f;
    float rx = 12.0f, ry = -22.0f, rz = 0.0f;
    int width = 960, height = 540, ss = 3;
    float env_rotation = 0.0f, env_intensity = 1.0f, key_light = 1.0f, exposure = 1.0f;
    // 映り込みの環境: --env studio|warm|neon|sky|dark|ファイル名.hdr
    std::string env = "studio";
    std::string background = "studio";  // studio / black / none
    // 縁取り: --border 太さ,奥ずらし,質感[,色 RRGGBB[,ベベル幅[,厚み[,発光]]]] を内側から順に (最大4本)
    struct Border {
        BorderLayerParams params;
        std::string material = "black";
        Vec3 tint{1, 1, 1};
        float emission = 0.0f;  // 発光の強さ (色 × この値が HDR の明るさ)
    };
    std::vector<Border> borders;
    std::string border_join = "round";
    // 文字アニメ: --progress を指定すると有効 (0〜1)
    float progress = -1.0f;
    std::string anim_unit = "chars", anim_order = "forward", anim_easing = "backout", anim_direction = "in";
    float anim_overlap = 0.6f;
    float anim_from[7] = {0, 0, -300, 0, 90, 0, 0};  // x,y,z,rx,ry,rz,拡大率(0〜)
    float anim_opacity = 1.0f;                       // 動き始めの不透明度 (0〜1)
    float anim_pivot[3] = {0, 0, 0};                 // 回転・拡大の中心のずれ
    BloomParams bloom;  // --bloom 強さ[,しきい値[,広がり 0〜1]]
    GlintParams glint;  // --glint 強さ[,しきい値[,本数[,角度[,長さ (高さに対する割合)]]]]
    ShineParams shine;  // --shine 強さ,位置(0〜1)[,角度[,幅[,ぼかし(0〜1)[,色 RRGGBB]]]]、--shine-target text|all|every
    // 傷や模様: --pattern 種類,当てる所[,強さ(0〜1)[,大きさ(px)[,角度[,色 RRGGBB]]]] (最大2つ)
    //   種類 hairline|scratch|satin|stripe|checker|dot|hex、当てる所 front|bevel|side|text|b1..b4|borders|all
    SurfacePatterns patterns{};
    int pattern_count = 0;
    // 多色グラデーション: --gradient 角度,whole|glyph,mul|replace,RRGGBB@位置(0〜100),...  当てる所: --gradient-target 0〜3 (1 = 側面も)
    ColorGradient gradient;
    // 縁取りごとのグラデーション: --border-gradient 縁取り(1〜4),角度,mul|replace,当てる所(0 前面とベベル/1 +側面/2 側面),RRGGBB@位置,...
    std::array<ColorGradient, kMaxBorderLayers> border_gradients{};
    // 文字ごとの質感: --letter 番号(1〜3):chars|pos:対象:前面・ベベルの質感[:側面の質感[:色 RRGGBB[:grad]]]
    //   例 --letter 1:chars:確:red:gold、--letter 2:pos:1,3-4:silver (grad で文字のグラデーションも掛ける)
    struct Letter {
        LetterSelect select = LetterSelect::None;
        std::string spec, face = "red", side;
        Vec3 tint{1, 1, 1};
        bool gradient = false;
    };
    std::array<Letter, kMaxLetterMaterials> letters{};
    // 虹色の映り込み: --iridescence 強さ(0〜1)[,厚さnm[,むら(0〜1)[,むらの大きさpx[,当てる所]]]]
    IridescenceParams iridescence;
    // 文字本体の発光: --glow 強さ(1 = 100%)[,色 RRGGBB|surface[,当てる所 face|front|bevel|side|text|b1..b4|borders|all]]
    TextGlowParams glow;
    // 文字の影: --shadow 濃さ(0〜1)[,距離px[,向き度[,ぼかしpx[,色 RRGGBB]]]]
    DropShadowParams shadow;
    // すき間の陰り: --ao 強さ(0〜1)[,範囲px]
    AoParams ao;
    // 被写界深度: --dof ぼけpx[,ピントの位置px[,ピントの範囲px[,ぼけきる奥行きpx]]]
    DofParams dof;
    // 側面の溝: --groove 本数[,幅px[,深さpx[,暗さ(0〜1)[,当てる所 0〜6]]]]
    SideGrooveParams groove;
    std::string out = "preview.ppm";
    // 項目を少しずつ動かしたときの形の作り直しの時間を測る (size / depth / bevel-width / bevel-depth / borderN)
    std::string bench;
};

bool preset_by_name(const std::string& name, MaterialPreset& out) {
    static const std::pair<const char*, MaterialPreset> table[] = {
        {"gold", MaterialPreset::Gold},           {"silver", MaterialPreset::Silver},
        {"copper", MaterialPreset::Copper},       {"chrome", MaterialPreset::Chrome},
        {"red", MaterialPreset::RedMetal},        {"blue", MaterialPreset::BlueMetal},
        {"green", MaterialPreset::GreenMetal},    {"pinkgold", MaterialPreset::PinkGold},
        {"white", MaterialPreset::WhitePlastic},  {"black", MaterialPreset::BlackPlastic},
        {"crystal", MaterialPreset::Crystal},     {"diamond", MaterialPreset::Diamond},
    };
    for (const auto& [n, p] : table) {
        if (name == n) {
            out = p;
            return true;
        }
    }
    return false;
}

PbrMaterial material_arg(const std::string& name, float roughness_scale) {
    MaterialPreset p = MaterialPreset::Gold;
    if (!preset_by_name(name, p)) std::fprintf(stderr, "unknown material '%s' (gold を使う)\n", name.c_str());
    PbrMaterial m = preset_material(p);
    m.roughness = std::clamp(m.roughness * roughness_scale, 0.0f, 1.0f);
    return m;
}

Vec3 hex_to_linear(const std::string& hex) {
    const unsigned long v = std::strtoul(hex.c_str(), nullptr, 16);
    return srgb_to_linear(Vec3{static_cast<float>((v >> 16) & 0xff) / 255.0f, static_cast<float>((v >> 8) & 0xff) / 255.0f,
                               static_cast<float>(v & 0xff) / 255.0f});
}

Options::Border parse_border(const std::string& arg) {
    std::vector<std::string> f;
    size_t start = 0;
    while (true) {
        const size_t comma = arg.find(',', start);
        f.push_back(arg.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    Options::Border b;
    if (f.size() > 0) b.params.width = static_cast<float>(std::atof(f[0].c_str()));
    if (f.size() > 1) b.params.step_back = static_cast<float>(std::atof(f[1].c_str()));
    if (f.size() > 2) b.material = f[2];
    if (f.size() > 3 && !f[3].empty()) b.tint = hex_to_linear(f[3]);
    if (f.size() > 4) {
        const float w = static_cast<float>(std::atof(f[4].c_str()));
        if (w > 0.0f) b.params.bevel = {BevelSides::Front, BevelProfile::Round, w, w, 4};
    }
    if (f.size() > 5) b.params.thickness = static_cast<float>(std::atof(f[5].c_str()));
    if (f.size() > 6) b.emission = static_cast<float>(std::atof(f[6].c_str()));
    return b;
}

bool parse(int argc, char** argv, Options& o) {
    for (int i = 1; i < argc; ++i) {
        const std::string k = argv[i];
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : ""; };
        auto f = [&]() { return static_cast<float>(std::atof(next())); };
        if (k == "--text") o.text = next();
        else if (k == "--font") o.font = next();
        else if (k == "--size") o.size = f();
        else if (k == "--tolerance") o.tolerance = f();
        else if (k == "--bevel-quality") {
            const std::string q = next();
            o.quality = q == "standard" ? BevelQuality::Standard : q == "highest" ? BevelQuality::Highest : BevelQuality::High;
        }
        else if (k == "--embolden") o.embolden = f();
        else if (k == "--depth") o.depth = f();
        else if (k == "--bevel-width") o.bevel_width = f();
        else if (k == "--bevel-depth") o.bevel_depth = f();
        else if (k == "--segments") o.bevel_segments = std::atoi(next());
        else if (k == "--profile") o.profile = next();
        else if (k == "--front") o.front = next();
        else if (k == "--bevel") o.bevel = next();
        else if (k == "--side") o.side = next();
        else if (k == "--material") o.front = o.bevel = o.side = next();
        else if (k == "--roughness-scale") o.roughness_scale = f();
        else if (k == "--rx") o.rx = f();
        else if (k == "--ry") o.ry = f();
        else if (k == "--rz") o.rz = f();
        else if (k == "--width") o.width = std::atoi(next());
        else if (k == "--height") o.height = std::atoi(next());
        else if (k == "--ss") o.ss = std::max(1, std::atoi(next()));
        else if (k == "--env") o.env = next();
        else if (k == "--env-rotation") o.env_rotation = f();
        else if (k == "--env-intensity") o.env_intensity = f();
        else if (k == "--key-light") o.key_light = f();
        else if (k == "--exposure") o.exposure = f();
        else if (k == "--background") o.background = next();
        else if (k == "--border") o.borders.push_back(parse_border(next()));
        else if (k == "--border-join") o.border_join = next();
        else if (k == "--progress") o.progress = f();
        else if (k == "--anim-unit") o.anim_unit = next();
        else if (k == "--anim-order") o.anim_order = next();
        else if (k == "--anim-easing") o.anim_easing = next();
        else if (k == "--anim-direction") o.anim_direction = next();
        else if (k == "--anim-overlap") o.anim_overlap = f();
        else if (k == "--anim-from") {
            // x,y,z,rx,ry,rz,scale
            std::string v = next();
            size_t start = 0;
            for (int n = 0; n < 7; ++n) {
                const size_t comma = v.find(',', start);
                o.anim_from[n] = static_cast<float>(std::atof(v.substr(start, comma - start).c_str()));
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
        }
        else if (k == "--anim-opacity") o.anim_opacity = f();
        else if (k == "--shine") {
            std::string v = next();
            std::vector<std::string> fs;
            size_t start = 0;
            while (true) {
                const size_t comma = v.find(',', start);
                fs.push_back(v.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
            auto num = [&](size_t idx, float def) {
                return idx < fs.size() && !fs[idx].empty() ? static_cast<float>(std::atof(fs[idx].c_str())) : def;
            };
            o.shine.strength = num(0, 1.0f);
            o.shine.position = num(1, 0.5f);
            o.shine.angle_deg = num(2, o.shine.angle_deg);
            o.shine.width = num(3, o.shine.width);
            o.shine.softness = num(4, o.shine.softness);
            if (fs.size() > 5 && !fs[5].empty()) o.shine.color = hex_to_linear(fs[5]);
        }
        else if (k == "--ao") {
            std::string v = next();
            const size_t comma = v.find(',');
            o.ao.strength = static_cast<float>(std::atof(v.substr(0, comma).c_str()));
            if (comma != std::string::npos) o.ao.radius = static_cast<float>(std::atof(v.substr(comma + 1).c_str()));
        }
        else if (k == "--letter") {
            std::string v = next();
            std::vector<std::string> fs;
            size_t start = 0;
            while (true) {
                const size_t colon = v.find(':', start);
                fs.push_back(v.substr(start, colon == std::string::npos ? std::string::npos : colon - start));
                if (colon == std::string::npos) break;
                start = colon + 1;
            }
            const int n = std::clamp(std::atoi(fs[0].c_str()), 1, kMaxLetterMaterials);
            Options::Letter& l = o.letters[static_cast<size_t>(n - 1)];
            l.select = fs.size() > 1 && fs[1] == "pos" ? LetterSelect::Positions : LetterSelect::Characters;
            if (fs.size() > 2) l.spec = fs[2];
            if (fs.size() > 3) l.face = fs[3];
            l.side = fs.size() > 4 && !fs[4].empty() ? fs[4] : l.face;
            if (fs.size() > 5 && !fs[5].empty()) l.tint = hex_to_linear(fs[5]);
            l.gradient = fs.size() > 6 && fs[6] == "grad";
        }
        else if (k == "--gradient-target") {
            o.gradient.slot_mask = gradient_slot_mask(static_cast<GradientTarget>(
                std::clamp(std::atoi(next()), 0, static_cast<int>(GradientTarget::Count) - 1)));
        }
        else if (k == "--groove") {
            std::string v = next();
            std::vector<float> fs;
            size_t start = 0;
            while (true) {
                const size_t comma = v.find(',', start);
                fs.push_back(static_cast<float>(std::atof(v.substr(start, comma == std::string::npos ? std::string::npos : comma - start).c_str())));
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
            o.groove.count = static_cast<int>(fs[0]);
            if (fs.size() > 1) o.groove.width = fs[1];
            if (fs.size() > 2) o.groove.depth = fs[2];
            if (fs.size() > 3) o.groove.darkness = fs[3];
            o.groove.slot_mask = side_groove_slot_mask(fs.size() > 4 ? static_cast<int>(fs[4]) : 0);
        }
        else if (k == "--dof") {
            std::string v = next();
            std::vector<float> fs;
            size_t start = 0;
            while (true) {
                const size_t comma = v.find(',', start);
                fs.push_back(static_cast<float>(std::atof(v.substr(start, comma == std::string::npos ? std::string::npos : comma - start).c_str())));
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
            o.dof.blur = fs[0];
            if (fs.size() > 1) o.dof.focus_offset = fs[1];
            if (fs.size() > 2) o.dof.focus_range = fs[2];
            if (fs.size() > 3) o.dof.falloff = fs[3];
        }
        else if (k == "--shadow") {
            std::string v = next();
            std::vector<std::string> fs;
            size_t start = 0;
            while (true) {
                const size_t comma = v.find(',', start);
                fs.push_back(v.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
            auto num = [&](size_t idx, float def) {
                return idx < fs.size() && !fs[idx].empty() ? static_cast<float>(std::atof(fs[idx].c_str())) : def;
            };
            o.shadow.opacity = num(0, 0.8f);
            o.shadow.distance = num(1, o.shadow.distance);
            o.shadow.angle_deg = num(2, o.shadow.angle_deg);
            o.shadow.blur = num(3, o.shadow.blur);
            if (fs.size() > 4 && fs[4].size() == 6) {
                const long c = std::strtol(fs[4].c_str(), nullptr, 16);
                o.shadow.color = {static_cast<float>((c >> 16) & 255) / 255.0f, static_cast<float>((c >> 8) & 255) / 255.0f,
                                  static_cast<float>(c & 255) / 255.0f};
            }
        }
        else if (k == "--glow") {
            std::string v = next();
            std::vector<std::string> fs;
            size_t start = 0;
            while (true) {
                const size_t comma = v.find(',', start);
                fs.push_back(v.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
            o.glow.strength = static_cast<float>(std::atof(fs[0].c_str()));
            if (fs.size() > 1 && !fs[1].empty()) {
                if (fs[1] == "surface") {
                    o.glow.mode = TextGlowColor::Surface;
                } else {
                    o.glow.color = hex_to_linear(fs[1]);
                }
            }
            if (fs.size() > 2) {
                static const std::pair<const char*, PatternTarget> kTargets[] = {
                    {"front", PatternTarget::TextFront}, {"bevel", PatternTarget::TextBevel}, {"side", PatternTarget::TextSide},
                    {"text", PatternTarget::TextAll},    {"b1", PatternTarget::Border1},      {"b2", PatternTarget::Border2},
                    {"b3", PatternTarget::Border3},      {"b4", PatternTarget::Border4},      {"borders", PatternTarget::BordersAll},
                    {"all", PatternTarget::Everything},
                };
                if (fs[2] == "face") o.glow.slot_mask = 0x3u;
                for (const auto& [name, target] : kTargets) {
                    if (fs[2] == name) o.glow.slot_mask = pattern_slot_mask(target);
                }
            }
        }
        else if (k == "--iridescence") {
            std::string v = next();
            std::vector<std::string> fs;
            size_t start = 0;
            while (true) {
                const size_t comma = v.find(',', start);
                fs.push_back(v.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
            auto num = [&](size_t idx, float def) {
                return idx < fs.size() && !fs[idx].empty() ? static_cast<float>(std::atof(fs[idx].c_str())) : def;
            };
            IridescenceParams& ip = o.iridescence;
            ip.strength = num(0, 1.0f);
            ip.thickness = num(1, ip.thickness);
            ip.variation = num(2, ip.variation);
            ip.scale = num(3, ip.scale);
            if (fs.size() > 4) {
                static const std::pair<const char*, PatternTarget> kTargets[] = {
                    {"front", PatternTarget::TextFront}, {"bevel", PatternTarget::TextBevel}, {"side", PatternTarget::TextSide},
                    {"text", PatternTarget::TextAll},    {"b1", PatternTarget::Border1},      {"b2", PatternTarget::Border2},
                    {"b3", PatternTarget::Border3},      {"b4", PatternTarget::Border4},      {"borders", PatternTarget::BordersAll},
                    {"all", PatternTarget::Everything},
                };
                if (fs[4] == "face") ip.slot_mask = 0x3u;
                for (const auto& [name, target] : kTargets) {
                    if (fs[4] == name) ip.slot_mask = pattern_slot_mask(target);
                }
            }
        }
        else if (k == "--gradient" || k == "--border-gradient") {
            std::string v = next();
            std::vector<std::string> fs;
            size_t start = 0;
            while (true) {
                const size_t comma = v.find(',', start);
                fs.push_back(v.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
            const bool border = k == "--border-gradient";
            int layer = 0;
            if (border) {
                layer = std::clamp(std::atoi(fs[0].c_str()), 1, kMaxBorderLayers);
                fs.erase(fs.begin());
            }
            ColorGradient& g = border ? o.border_gradients[static_cast<size_t>(layer - 1)] : o.gradient;
            g.enabled = true;
            g.angle_deg = static_cast<float>(std::atof(fs[0].c_str()));
            if (border) {
                g.blend = fs.size() > 1 && fs[1] == "replace" ? GradientBlend::Replace : GradientBlend::Multiply;
                g.slot_mask = border_gradient_slot_mask(
                    layer, static_cast<GradientTarget>(fs.size() > 2 ? std::clamp(std::atoi(fs[2].c_str()), 0, 2) : 0));
            } else {
                g.range = fs.size() > 1 && fs[1] == "glyph" ? GradientRange::PerGlyph : GradientRange::Whole;
                g.blend = fs.size() > 2 && fs[2] == "replace" ? GradientBlend::Replace : GradientBlend::Multiply;
            }
            g.count = 0;
            for (size_t si = 3; si < fs.size() && g.count < kMaxGradientStops; ++si) {
                const size_t at = fs[si].find('@');
                GradientStop& st = g.stops[static_cast<size_t>(g.count++)];
                st.color = hex_to_linear(fs[si].substr(0, at));
                st.position = at == std::string::npos ? 0.0f : static_cast<float>(std::atof(fs[si].c_str() + at + 1)) / 100.0f;
            }
            sort_gradient_stops(g);
        }
        else if (k == "--pattern") {
            std::string v = next();
            std::vector<std::string> fs;
            size_t start = 0;
            while (true) {
                const size_t comma = v.find(',', start);
                fs.push_back(v.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
            auto num = [&](size_t idx, float def) {
                return idx < fs.size() && !fs[idx].empty() ? static_cast<float>(std::atof(fs[idx].c_str())) : def;
            };
            if (o.pattern_count >= kMaxSurfacePatterns) {
                std::fprintf(stderr, "--pattern は %d つまで\n", kMaxSurfacePatterns);
                continue;
            }
            static const char* const kTypes[] = {"none", "hairline", "scratch", "satin", "stripe", "checker", "dot", "hex"};
            static const std::pair<const char*, PatternTarget> kTargets[] = {
                {"front", PatternTarget::TextFront}, {"bevel", PatternTarget::TextBevel}, {"side", PatternTarget::TextSide},
                {"text", PatternTarget::TextAll},    {"b1", PatternTarget::Border1},      {"b2", PatternTarget::Border2},
                {"b3", PatternTarget::Border3},      {"b4", PatternTarget::Border4},      {"borders", PatternTarget::BordersAll},
                {"all", PatternTarget::Everything},
            };
            SurfacePattern& pat = o.patterns[static_cast<size_t>(o.pattern_count++)];
            for (int t = 0; t < kPatternTypeCount; ++t) {
                if (fs[0] == kTypes[t]) pat.type = static_cast<PatternType>(t);
            }
            if (pat.type == PatternType::None) std::fprintf(stderr, "unknown pattern '%s'\n", fs[0].c_str());
            pat.slot_mask = pattern_slot_mask(PatternTarget::TextFront);
            for (const auto& [name, target] : kTargets) {
                if (fs.size() > 1 && fs[1] == name) pat.slot_mask = pattern_slot_mask(target);
            }
            pat.strength = num(2, pat.strength);
            pat.scale = num(3, pat.scale);
            pat.angle_deg = num(4, pat.angle_deg);
            if (fs.size() > 5 && !fs[5].empty()) pat.color = hex_to_linear(fs[5]);
        }
        else if (k == "--glint") {
            std::string v = next();
            float vals[5] = {1.0f, o.glint.threshold, static_cast<float>(o.glint.rays), o.glint.angle_deg, o.glint.length};
            size_t start = 0;
            for (int n = 0; n < 5; ++n) {
                const size_t comma = v.find(',', start);
                vals[n] = static_cast<float>(std::atof(v.substr(start, comma - start).c_str()));
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
            o.glint.intensity = vals[0];
            o.glint.threshold = vals[1];
            o.glint.rays = static_cast<int>(vals[2]);
            o.glint.angle_deg = vals[3];
            o.glint.length = vals[4];
        }
        else if (k == "--shine-target") {
            const std::string t = next();
            o.shine.slot_mask = shine_slot_mask(t == "all" ? ShineTarget::AllFrontBevel
                                                : t == "every" ? ShineTarget::Everything
                                                               : ShineTarget::TextFrontBevel);
        }
        else if (k == "--bloom") {
            std::string v = next();
            float vals[3] = {o.bloom.intensity, o.bloom.threshold, o.bloom.scatter};
            size_t start = 0;
            for (int n = 0; n < 3; ++n) {
                const size_t comma = v.find(',', start);
                vals[n] = static_cast<float>(std::atof(v.substr(start, comma - start).c_str()));
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
            o.bloom.intensity = vals[0];
            o.bloom.threshold = vals[1];
            o.bloom.scatter = vals[2];
        }
        else if (k == "--anim-pivot") {
            std::string v = next();
            size_t start = 0;
            for (int n = 0; n < 3; ++n) {
                const size_t comma = v.find(',', start);
                o.anim_pivot[n] = static_cast<float>(std::atof(v.substr(start, comma - start).c_str()));
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
        }
        else if (k == "--out") o.out = next();
        else if (k == "--bench") o.bench = next();
        else {
            std::fprintf(stderr, "unknown option %s\n", k.c_str());
            return false;
        }
    }
    return true;
}

// ---- ソフトウェアラスタライズ ----

struct Pixel {
    float depth = 1.0f;
    Vec3 color;          // 乗算済みα (GPU の scene.hlsl と同じ)
    float alpha = 0.0f;  // 0 = 何も描いていない
};

Vec4 mul(const Mat4& m, Vec3 p) { return m * Vec4{p.x, p.y, p.z, 1.0f}; }

}  // namespace

int main(int argc, char** argv) {
    Options o;
    if (!parse(argc, argv, o)) return 2;
    const auto t0 = std::chrono::steady_clock::now();

    const float tolerance = o.tolerance > 0.0f ? o.tolerance : bevel_quality_curve_tolerance(o.quality);
    FreeTypeGlyphSource source(o.font.c_str(), o.size, o.embolden, tolerance);
    if (!source.ok()) {
        std::fprintf(stderr, "font load failed: %s\n", o.font.c_str());
        return 1;
    }
    TextMeshParams mp;
    mp.layout.align = Align::Center;
    mp.extrude.depth = o.depth;
    mp.extrude.bevel.sides = BevelSides::Front;
    {
        static const std::pair<const char*, BevelProfile> profiles[] = {
            {"flat", BevelProfile::Flat},     {"round", BevelProfile::Round},   {"concave", BevelProfile::Concave},
            {"step", BevelProfile::Step},     {"double", BevelProfile::Double}, {"ogee", BevelProfile::Ogee},
            {"groove", BevelProfile::Groove}, {"bead", BevelProfile::Bead},
        };
        mp.extrude.bevel.profile = BevelProfile::Round;
        bool found = false;
        for (const auto& [n, pr] : profiles) {
            if (o.profile == n) {
                mp.extrude.bevel.profile = pr;
                found = true;
            }
        }
        if (!found) std::fprintf(stderr, "unknown profile '%s' (round を使う)\n", o.profile.c_str());
    }
    mp.extrude.bevel.width = o.bevel_width;
    mp.extrude.bevel.depth = o.bevel_depth;
    mp.extrude.bevel.segments =
        o.bevel_segments > 0 ? std::min(o.bevel_segments, kMaxBevelSegments)
                             : auto_bevel_segments(mp.extrude.bevel.profile, o.bevel_width, o.bevel_depth, o.quality, 4);
    // 縁取りのベベルの段数も精度から自動 (プラグインと同じ)
    for (auto& b : o.borders) {
        BevelParams& bp = b.params.bevel;
        if (bp.sides != BevelSides::None) bp.segments = auto_bevel_segments(bp.profile, bp.width, bp.depth, o.quality, 2);
    }
    if (o.bevel_width <= 0.0f || o.bevel_depth <= 0.0f) mp.extrude.bevel.sides = BevelSides::None;
    const BorderJoin join = o.border_join == "miter"    ? BorderJoin::Miter
                            : o.border_join == "square" ? BorderJoin::Square
                                                        : BorderJoin::Round;
    for (auto& b : o.borders) {
        b.params.join = join;
        mp.borders.layers.push_back(b.params);
    }
    const bool animated = o.progress >= 0.0f;
    mp.borders_per_glyph = animated && o.anim_unit != "whole";
    const std::u32string text32 = utf8_to_utf32(o.text);
    if (!o.bench.empty()) {
        // プラグインで項目をドラッグしたときと同じく、値を少しずつ変えて 20 回作り直す (作り置きあり/なし)
        constexpr int kSteps = 20;
        const auto measure = [&](bool use_cache) {
            TextMeshCache cache;
            build_text_mesh(text32, source, mp, &cache);
            double total = 0.0;
            for (int i = 1; i <= kSteps; ++i) {
                TextMeshParams p = mp;
                const float d = 0.1f * static_cast<float>(i);
                float size = o.size;
                if (o.bench == "size") size += d;
                else if (o.bench == "depth") p.extrude.depth += d;
                else if (o.bench == "bevel-width") p.extrude.bevel.width += d;
                else if (o.bench == "bevel-depth") p.extrude.bevel.depth += d;
                else if (o.bench.rfind("border", 0) == 0) {
                    const auto n = static_cast<size_t>(std::max(1, std::atoi(o.bench.c_str() + 6)));
                    if (n <= p.borders.layers.size()) p.borders.layers[n - 1].width += d;
                }
                FreeTypeGlyphSource src(o.font.c_str(), size, o.embolden, tolerance);
                const auto t = std::chrono::steady_clock::now();
                const TextMesh m = build_text_mesh(text32, src, p, use_cache ? &cache : nullptr);
                total += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
                if (m.empty()) std::fprintf(stderr, "empty mesh\n");
                if (use_cache && i == kSteps) {
                    std::fprintf(stderr, "  最後の 1 回で作り直した数: shapes=%d bevels=%d borders2d=%d borders3d=%d\n", cache.rebuilt_shapes,
                                 cache.rebuilt_bevels, cache.borders.rebuilt_2d, cache.borders.rebuilt_3d);
                }
            }
            return total / kSteps;
        };
        const double without = measure(false);
        const double with = measure(true);
        std::fprintf(stderr, "bench %s: 1回あたり 作り置きなし %.1fms / あり %.1fms\n", o.bench.c_str(), without, with);
        return 0;
    }
    const TextMesh mesh = build_text_mesh(text32, source, mp);
    TriangleList tris;
    std::size_t opaque_count = 0;  // 先頭から不透明な頂点の数 (後ろは半透明の文字)
    std::vector<TranslucentGlyph> translucent;
    if (animated) {
        TextAnimParams ap;
        ap.unit = o.anim_unit == "words"    ? AnimUnit::Words
                  : o.anim_unit == "lines"  ? AnimUnit::Lines
                  : o.anim_unit == "whole"  ? AnimUnit::Whole
                                            : AnimUnit::CharactersExcludingSpaces;
        ap.order = o.anim_order == "reverse"  ? AnimOrder::Reverse
                   : o.anim_order == "random" ? AnimOrder::Random
                   : o.anim_order == "center" ? AnimOrder::CenterOut
                   : o.anim_order == "outside" ? AnimOrder::OutsideIn
                                               : AnimOrder::Forward;
        ap.easing = o.anim_easing == "linear"     ? Easing::Linear
                    : o.anim_easing == "easeout"  ? Easing::EaseOut
                    : o.anim_easing == "elastic"  ? Easing::ElasticOut
                    : o.anim_easing == "bounce"   ? Easing::BounceOut
                                                  : Easing::BackOut;
        ap.direction = o.anim_direction == "out" ? AnimDirection::Out : AnimDirection::In;
        ap.overlap = o.anim_overlap;
        ap.transform.position = {o.anim_from[0], o.anim_from[1], o.anim_from[2]};
        ap.transform.rotation_deg = {o.anim_from[3], o.anim_from[4], o.anim_from[5]};
        ap.transform.scale = {o.anim_from[6], o.anim_from[6], o.anim_from[6]};
        ap.transform.opacity = o.anim_opacity;
        ap.transform.pivot = {o.anim_pivot[0], o.anim_pivot[1], o.anim_pivot[2]};
        AnimatedTextMesh am = animate_text_mesh_layered(mesh, text32, ap, o.progress);
        tris = std::move(am.triangles);
        opaque_count = am.opaque_count;
        translucent = std::move(am.translucent);
    } else {
        tris = concat_triangles(mesh);
        opaque_count = tris.size();
    }
    const auto t_mesh = std::chrono::steady_clock::now();

    EnvImage env_image;
    {
        static const std::pair<const char*, EnvPreset> kEnvs[] = {
            {"studio", EnvPreset::Studio}, {"warm", EnvPreset::Warm}, {"neon", EnvPreset::Neon},
            {"sky", EnvPreset::Sky},       {"dark", EnvPreset::Dark},
        };
        for (const auto& [name, preset] : kEnvs) {
            if (o.env == name) env_image = make_preset_environment(preset, 1024);
        }
        if (env_image.empty()) {
            // 画像ファイル (.hdr)。8 ビット画像はプラグイン (WIC) だけが読む
            std::FILE* fp = std::fopen(o.env.c_str(), "rb");
            if (!fp) {
                std::fprintf(stderr, "--env: 開けません: %s\n", o.env.c_str());
                return 1;
            }
            std::vector<std::uint8_t> bytes;
            unsigned char buf[65536];
            size_t got = 0;
            while ((got = std::fread(buf, 1, sizeof(buf), fp)) > 0) bytes.insert(bytes.end(), buf, buf + got);
            std::fclose(fp);
            EnvImage loaded;
            std::string err;
            if (!parse_radiance_hdr(bytes, loaded, &err)) {
                std::fprintf(stderr, "--env: %s: %s\n", o.env.c_str(), err.c_str());
                return 1;
            }
            env_image = resample_equirect(loaded, 1024);
        }
    }
    const EnvMips env = prefilter_environment(env_image, 6, 64);
    const auto t_env = std::chrono::steady_clock::now();

    MeshMaterials mm;
    FaceMaterials& fm = mm.text;
    fm.front = material_arg(o.front, o.roughness_scale);
    fm.bevel = material_arg(o.bevel, o.roughness_scale);
    fm.side = material_arg(o.side, o.roughness_scale);
    fm.back = fm.side;
    for (size_t i = 0; i < o.borders.size() && i < mm.borders.size(); ++i) {
        PbrMaterial bm = tinted(material_arg(o.borders[i].material, o.roughness_scale), o.borders[i].tint);
        bm.emission = o.borders[i].tint * o.borders[i].emission;
        mm.borders[i] = uniform_face_materials(bm);
    }
    LetterMaterials letters{};
    for (size_t k = 0; k < letters.size(); ++k) {
        const Options::Letter& l = o.letters[k];
        if (l.select == LetterSelect::None) continue;
        letters[k].select = l.select;
        letters[k].spec = utf8_to_utf32(l.spec);
        const PbrMaterial face = tinted(material_arg(l.face, o.roughness_scale), l.tint);
        const PbrMaterial side = tinted(material_arg(l.side, o.roughness_scale), l.tint);
        letters[k].materials = {face, face, side, side};
        letters[k].gradient = l.gradient;
    }
    const std::vector<std::uint8_t> letter_ids = letter_material_ids(utf8_to_utf32(o.text), letters);
    LightingParams lp;
    lp.env_rotation_deg = o.env_rotation;
    lp.env_intensity = o.env_intensity;
    lp.key_light = o.key_light;
    lp.exposure = o.exposure;

    const int W = o.width * o.ss, H = o.height * o.ss;
    Camera cam;  // 既定: 視点距離 1024、z=0 の面で 1 単位 = 1px
    cam.focal_px = 1024.0f * static_cast<float>(o.ss);
    cam.eye = {0, 0, -1024.0f};
    const Mat3 rot = rotation_xyz(o.rx, o.ry, o.rz);
    const Mat4 world = make_transform(rot, {0, 0, 0});
    const Mat4 vp = perspective_px(static_cast<float>(W), static_cast<float>(H), cam.focal_px, cam.near_z, cam.far_z) *
                    view_matrix(cam);
    const Mat4 wvp = vp * world;

    std::vector<Pixel> fb(static_cast<size_t>(W) * static_cast<size_t>(H));
    struct SV {
        float sx, sy, z, inv_w;
        Vec3 wpos, n, opos, onrm, rest;
        FaceId face;
    };
    // シャイン (GPU の scene.hlsl の shine_light と同じ)
    const bool shine_on = o.shine.strength > 0.0f;
    const Vec2 shine_dir = shine_direction(o.shine.angle_deg);
    const float shine_c = shine_center(mesh.bounds, o.shine);
    // mode: 0 不透明 (深度 LESS で色と深度) / 1 深度だけ / 2 深度が同じ所だけ色を重ねる (GPU の半透明の描き方と同じ)
    auto raster = [&](std::size_t begin, std::size_t end, int mode, float opacity) {
        for (size_t i = begin; i + 2 < end; i += 3) {
            SV v[3];
            bool clip = false;
            for (int k = 0; k < 3; ++k) {
                const MeshVertex& mv = tris[i + static_cast<size_t>(k)];
                const Vec4 c = mul(wvp, mv.pos);
                if (c.w <= cam.near_z * 0.5f) clip = true;
                const float iw = 1.0f / c.w;
                v[k].sx = (c.x * iw * 0.5f + 0.5f) * static_cast<float>(W);
                v[k].sy = (0.5f - c.y * iw * 0.5f) * static_cast<float>(H);
                v[k].z = c.z * iw;
                v[k].inv_w = iw;
                v[k].wpos = rot * mv.pos;
                v[k].opos = mv.pos;
                v[k].n = rot * mv.normal;
                v[k].onrm = mv.normal;
                v[k].rest = mv.rest;
                v[k].face = mv.face;
            }
            if (clip) continue;
            // 裏面カリング: 規約は「表面を見て画面上で時計回り」= y下の画面で符号付き面積が正
            const float area = (v[1].sx - v[0].sx) * (v[2].sy - v[0].sy) - (v[2].sx - v[0].sx) * (v[1].sy - v[0].sy);
            if (area <= 0.0f) continue;
            const int x0 = std::max(0, static_cast<int>(std::floor(std::min({v[0].sx, v[1].sx, v[2].sx}))));
            const int x1 = std::min(W - 1, static_cast<int>(std::ceil(std::max({v[0].sx, v[1].sx, v[2].sx}))));
            const int y0 = std::max(0, static_cast<int>(std::floor(std::min({v[0].sy, v[1].sy, v[2].sy}))));
            const int y1 = std::min(H - 1, static_cast<int>(std::ceil(std::max({v[0].sy, v[1].sy, v[2].sy}))));
            const PbrMaterial& face_mat = letter_mesh_material(mm, letters, letter_ids, v[0].face, tris[i].letter);
            const int letter_id = letter_material_id(letter_ids, v[0].face, tris[i].letter);
            const int slot = mesh_material_slot(v[0].face);
            bool patterned = false;
            for (const SurfacePattern& pat : o.patterns) {
                if (pat.type != PatternType::None && ((pat.slot_mask >> slot) & 1u)) patterned = true;
            }
            GradientSet gradients;
            gradients.text = o.gradient;
            gradients.borders = o.border_gradients;
            const int glayer = std::min(static_cast<int>(v[0].face.layer), kMaxBorderLayers);
            const ColorGradient* own = glayer >= 1 ? &o.border_gradients[static_cast<size_t>(glayer - 1)] : nullptr;
            const bool letter_grad = letter_id == 0 || letters[static_cast<size_t>(letter_id - 1)].gradient;
            const bool graded = letter_grad && ((o.gradient.enabled && ((text_gradient_mask(gradients) >> slot) & 1u)) ||
                                                (own && own->enabled && ((own->slot_mask >> slot) & 1u)));
            const Bounds& lbox = mesh.layer_bounds[static_cast<size_t>(glayer)];
            const bool iridescent = o.iridescence.strength > 0.0f && ((o.iridescence.slot_mask >> slot) & 1u);
            const bool grooved = o.groove.count > 0 && ((o.groove.slot_mask >> slot) & 1u);
            const Vec2 side_range = mesh.side_z[std::min<std::size_t>(v[0].face.layer, kMaxBorderLayers)];
            const MeshVertex& gv = tris[i];  // 文字の外接矩形は三角形の中で同じ
            const Vec2 gbox_lo = o.gradient.range == GradientRange::PerGlyph ? Vec2{gv.glyph_lo_x, gv.glyph_lo_y}
                                                                             : Vec2{mesh.letters_bounds.min.x, mesh.letters_bounds.min.y};
            const Vec2 gbox_hi = o.gradient.range == GradientRange::PerGlyph ? Vec2{gv.glyph_hi_x, gv.glyph_hi_y}
                                                                             : Vec2{mesh.letters_bounds.max.x, mesh.letters_bounds.max.y};
            for (int y = y0; y <= y1; ++y) {
                for (int x = x0; x <= x1; ++x) {
                    const float px = static_cast<float>(x) + 0.5f, py = static_cast<float>(y) + 0.5f;
                    float w0 = (v[2].sx - v[1].sx) * (py - v[1].sy) - (v[2].sy - v[1].sy) * (px - v[1].sx);
                    float w1 = (v[0].sx - v[2].sx) * (py - v[2].sy) - (v[0].sy - v[2].sy) * (px - v[2].sx);
                    float w2 = (v[1].sx - v[0].sx) * (py - v[0].sy) - (v[1].sy - v[0].sy) * (px - v[0].sx);
                    if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                    w0 /= area;
                    w1 /= area;
                    w2 /= area;
                    const float z = w0 * v[0].z + w1 * v[1].z + w2 * v[2].z;
                    Pixel& p = fb[static_cast<size_t>(y) * static_cast<size_t>(W) + static_cast<size_t>(x)];
                    if (mode == 2 ? z > p.depth : z >= p.depth) continue;
                    if (mode == 1) {
                        p.depth = z;
                        continue;
                    }
                    // 透視補正の補間
                    const float a = w0 * v[0].inv_w, b = w1 * v[1].inv_w, c = w2 * v[2].inv_w;
                    const float s = 1.0f / (a + b + c);
                    const Vec3 wpos = (v[0].wpos * a + v[1].wpos * b + v[2].wpos * c) * s;
                    Vec3 n = (v[0].n * a + v[1].n * b + v[2].n * c) * s;
                    // 傷や模様 (GPU の scene.hlsl の apply_patterns と同じ): 文字の座標で法線・色・粗さを変える
                    PbrMaterial mat = face_mat;
                    if (graded || patterned || iridescent) {
                        const Vec3 rp = (v[0].rest * a + v[1].rest * b + v[2].rest * c) * s;
                        if (graded) {
                            apply_gradients(gradients, slot, rp, gbox_lo, gbox_hi, {lbox.min.x, lbox.min.y},
                                            {lbox.max.x, lbox.max.y}, mat);
                        }
                        if (iridescent) apply_iridescence(o.iridescence, slot, rp, mat);
                    }
                    float groove_occ = 1.0f;
                    if (patterned || grooved) {
                        const Vec3 op = (v[0].rest * a + v[1].rest * b + v[2].rest * c) * s;
                        Vec3 on = normalize((v[0].onrm * a + v[1].onrm * b + v[2].onrm * c) * s);
                        if (patterned) apply_surface_patterns(o.patterns, slot, op, on, mat);
                        // 側面の溝 (GPU の scene.hlsl の apply_side_groove と同じ): 模様の後に傾ける
                        if (grooved) groove_occ = apply_side_groove(o.groove, slot, op.z, side_range, on);
                        n = rot * on;
                    }
                    apply_text_glow(o.glow, slot, mat);  // 文字本体の発光 (グラデーション・模様の後の色)
                    Vec3 col;
                    if (groove_occ < 1.0f) {
                        // 溝の奥は光だけ暗くする (発光はそのまま)
                        PbrMaterial lit = mat;
                        lit.emission = {};
                        col = shade_surface(lit, n, cam.eye - wpos, env, lp) * groove_occ + mat.emission * lp.exposure;
                    } else {
                        col = shade_surface(mat, n, cam.eye - wpos, env, lp);
                    }
                    Vec3 nn = normalize(n);
                    const Vec3 vv = normalize(cam.eye - wpos);
                    if (dot(nn, vv) < 0.0f) nn = -nn;
                    const float coverage = surface_coverage(mat, nn, vv);
                    if (shine_on && ((o.shine.slot_mask >> mesh_material_slot(v[0].face)) & 1u)) {
                        const Vec3 opos = (v[0].opos * a + v[1].opos * b + v[2].opos * c) * s;
                        const float sp = shine_profile(opos, shine_dir, shine_c, o.shine.width, o.shine.softness);
                        col = col + o.shine.color * (o.shine.strength * sp * lp.exposure);
                    }
                    if (mode == 0) {
                        p.depth = z;
                        p.color = col;
                        p.alpha = coverage;
                    } else {
                        const float cover_a = opacity * coverage;
                        p.color = col * opacity + p.color * (1.0f - cover_a);
                        p.alpha = cover_a + p.alpha * (1.0f - cover_a);
                    }
                }
            }
        }
    };
    raster(0, std::min(opaque_count, tris.size()), 0, 1.0f);
    // 半透明の文字: 奥から順に
    std::vector<std::pair<float, const TranslucentGlyph*>> order;
    for (const TranslucentGlyph& g : translucent) order.emplace_back(mul(wvp, g.center).w, &g);
    std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (const auto& [w, g] : order) {
        (void)w;
        raster(g->first, g->first + g->count, 1, g->opacity);
        raster(g->first, g->first + g->count, 2, g->opacity);
    }
    // すき間の陰り (GPU と同じく、描いた直後の深度から。色だけ暗くする)
    if (o.ao.strength > 0.0f) {
        AoCamera ac;
        ac.width = W;
        ac.height = H;
        ac.focal_px = cam.focal_px;
        ac.near_z = cam.near_z;
        ac.far_z = cam.far_z;
        std::vector<float> depth(fb.size());
        for (size_t i = 0; i < fb.size(); ++i) depth[i] = fb[i].alpha > 0.0f ? fb[i].depth : 1.0f;
        const std::vector<float> ao = blur_ao(compute_ao_raw(depth, ac, o.ao), depth, ac, o.ao);
        for (size_t i = 0; i < fb.size(); ++i) fb[i].color = fb[i].color * ao_factor(ao[i], o.ao);
    }
    // 被写界深度 (GPU と同じく、すき間の陰りの後・ブルームの前)。ピント = 視点から注視点 (原点) まで + ずらし
    if (o.dof.blur > 0.0f) {
        HdrImage hdr(W, H);
        std::vector<float> depth(fb.size());
        for (size_t i = 0; i < fb.size(); ++i) {
            hdr.pixels[i] = {fb[i].color.x, fb[i].color.y, fb[i].color.z, fb[i].alpha};
            depth[i] = fb[i].alpha > 0.0f ? fb[i].depth : 1.0f;
        }
        const float focus_z = length(cam.target - cam.eye) + o.dof.focus_offset;
        apply_depth_of_field(hdr, depth, cam.near_z, cam.far_z, focus_z, o.dof, static_cast<float>(o.ss),
                             dof_downsample_factor(o.ss));
        for (size_t i = 0; i < fb.size(); ++i) {
            fb[i].color = {hdr.pixels[i].x, hdr.pixels[i].y, hdr.pixels[i].z};
            fb[i].alpha = hdr.pixels[i].w;
        }
    }
    // 影の元 (GPU と同じく、ブルームの前の α から作る)。試し描きは o.ss 倍で描くので、距離とぼかしも o.ss 倍
    HdrImage shadow_src, shadow_mask;
    DropShadowParams shadow_ss = o.shadow;
    shadow_ss.blur *= static_cast<float>(o.ss);
    if (o.shadow.opacity > 0.0f) {
        shadow_src = HdrImage(W, H);
        for (size_t i = 0; i < fb.size(); ++i) shadow_src.pixels[i] = {0.0f, 0.0f, 0.0f, fb[i].alpha};
        shadow_mask = compute_drop_shadow_mask(shadow_src, shadow_ss);
    }
    // ブルーム (GPU と同じく、トーンマップの前の HDR・乗算済みαで)
    if (o.bloom.intensity > 0.0f || o.glint.intensity > 0.0f) {
        HdrImage hdr(W, H);
        for (size_t i = 0; i < fb.size(); ++i) hdr.pixels[i] = {fb[i].color.x, fb[i].color.y, fb[i].color.z, fb[i].alpha};
        apply_glow(hdr, o.bloom, o.glint);
        for (size_t i = 0; i < fb.size(); ++i) {
            fb[i].color = {hdr.pixels[i].x, hdr.pixels[i].y, hdr.pixels[i].z};
            fb[i].alpha = hdr.pixels[i].w;
        }
    }
    const auto t_raster = std::chrono::steady_clock::now();

    // トーンマップ → ガンマ → 縮小 (α = 覆った割合)
    const bool with_alpha = o.background == "none";
    std::vector<unsigned char> img(static_cast<size_t>(o.width) * static_cast<size_t>(o.height) * (with_alpha ? 4 : 3));
    for (int y = 0; y < o.height; ++y) {
        for (int x = 0; x < o.width; ++x) {
            Vec3 sum{};
            float cover = 0.0f;
            for (int j = 0; j < o.ss; ++j) {
                for (int i = 0; i < o.ss; ++i) {
                    const int X = x * o.ss + i, Y = y * o.ss + j;
                    const Pixel& p = fb[static_cast<size_t>(Y) * static_cast<size_t>(W) + static_cast<size_t>(X)];
                    // GPU の変換パス (post.hlsl) と同じく、αで割り戻してトーンマップ → pow(1/2.2) → αを掛け直す
                    auto g = [](float f) { return std::pow(std::clamp(f, 0.0f, 1.0f), 1.0f / 2.2f); };
                    Vec3 fg;
                    float alpha = p.alpha;
                    if (p.alpha > 0.0f) {
                        const Vec3 c = tonemap_aces(p.color * (1.0f / p.alpha));
                        fg = Vec3{g(c.x), g(c.y), g(c.z)} * p.alpha;
                    }
                    if (o.shadow.opacity > 0.0f) {
                        // GPU の post.hlsl と同じ: トーンマップの後、文字の後ろに影を置く
                        const float s = drop_shadow_alpha(shadow_src, shadow_mask, shadow_ss, X, Y, static_cast<float>(o.ss));
                        const Vec4 d = drop_shadow_composite({fg.x, fg.y, fg.z, alpha}, o.shadow.color, s);
                        fg = {d.x, d.y, d.z};
                        alpha = d.w;
                    }
                    cover += alpha;
                    Vec3 bg;
                    if (o.background == "studio") {
                        const float t = static_cast<float>(Y) / static_cast<float>(H);
                        const Vec3 c = Vec3{0.010f, 0.012f, 0.020f} * (1.0f - t) + Vec3{0.050f, 0.040f, 0.060f} * t;
                        bg = Vec3{g(c.x), g(c.y), g(c.z)};
                    }
                    sum = sum + fg + bg * (1.0f - alpha);
                }
            }
            const float inv = 1.0f / static_cast<float>(o.ss * o.ss);
            const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(o.width) + static_cast<size_t>(x)) *
                               (with_alpha ? 4 : 3);
            auto q = [](float f) { return static_cast<unsigned char>(std::lround(std::clamp(f, 0.0f, 1.0f) * 255.0f)); };
            img[idx] = q(sum.x * inv);
            img[idx + 1] = q(sum.y * inv);
            img[idx + 2] = q(sum.z * inv);
            if (with_alpha) img[idx + 3] = q(cover * inv);
        }
    }
    FILE* fp = std::fopen(o.out.c_str(), "wb");
    if (!fp) return 1;
    if (with_alpha)
        std::fprintf(fp, "P7\nWIDTH %d\nHEIGHT %d\nDEPTH 4\nMAXVAL 255\nTUPLTYPE RGB_ALPHA\nENDHDR\n", o.width, o.height);
    else
        std::fprintf(fp, "P6\n%d %d\n255\n", o.width, o.height);
    std::fwrite(img.data(), 1, img.size(), fp);
    std::fclose(fp);

    auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
    std::fprintf(stderr, "triangles=%zu mesh=%.1fms env=%.1fms raster=%.1fms -> %s\n", tris.size() / 3,
                 ms(t0, t_mesh), ms(t_mesh, t_env), ms(t_env, t_raster), o.out.c_str());
    return 0;
}
