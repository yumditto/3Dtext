//----------------------------------------------------------------------------------
//	3Dテキスト B方式 本番プラグイン (text3d_b.aux2) フェーズB2b / B3 (複数の縁取り)
//
//	1 つの汎用プラグイン (.aux2) の中で、次の 2 つを登録する。
//	  - メディアオブジェクト「3Dテキスト（質感）」(register_filter_plugin)。
//	    自前の D3D11 で金属の質感の文字を描き、オブジェクトの画像として本体に渡す (B方式)
//	  - ウィンドウ「3Dテキスト エディタ」(register_window_client)。選択中のオブジェクトを 3D で表示し、
//	    マウスで回した結果を call_edit_section でオブジェクトの設定へ書き戻す (Undo できる)
//	同じ DLL の中なので、ウィンドウはフィルタが最後に描いた内容 (メッシュと設定) をメモリで共有して描く。
//
//	検証 (B1・B1.5) で確かめた前提:
//	  - .aux2 からメディアオブジェクトとウィンドウを同時に登録できる (#14)
//	  - ウィンドウは自前のデバイスで描く (本体のデバイスを UI スレッドから同時に使ってよいか不明なため) (#15)
//	  - set_effect_item_value / set_effect_data_value で書き戻せる。項目名 = 設定名 (#16)
//	手順は docs/phaseB2b-plugin.md、縁取りは docs/phaseB3-borders.md
//----------------------------------------------------------------------------------
#include "aviutl2_sdk.hpp"

#include <d3d11_1.h>
#include <dxgi1_2.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../text3d/dwrite_glyph_source.hpp"
#include "d3d_renderer.hpp"
#include "env_loader.hpp"
#include "gpu_text_mesh.hpp"
#include "material_items.hpp"
#include "preset_io.hpp"
#include "text3d/alias.hpp"
#include "text3d/ambient_occlusion.hpp"
#include "text3d/bevel.hpp"
#include "text3d/camera.hpp"
#include "text3d/depth_of_field.hpp"
#include "text3d/drop_shadow.hpp"
#include "text3d/gradient.hpp"
#include "text3d/letter_material.hpp"
#include "text3d/perf_stats.hpp"
#include "text3d/preset_file.hpp"
#include "text3d/iridescence.hpp"
#include "text3d/side_groove.hpp"
#include "text3d/supersample.hpp"
#include "text3d/surface_pattern.hpp"
#include "text3d/text_animator.hpp"
#include "text3d/text_glow.hpp"

namespace {

using namespace text3d;
using text3d::win::GpuVertex;
using Microsoft::WRL::ComPtr;

constexpr wchar_t kFilterName[] = L"3Dテキスト（質感）";
constexpr wchar_t kWindowName[] = L"3Dテキスト エディタ";
constexpr wchar_t kWindowClass[] = L"Text3DBEditorWindow";
constexpr wchar_t kViewClass[] = L"Text3DBEditorView";
// ウィンドウから書き戻す設定項目の名前 (設定名 = エイリアスのキー。B1.5 #16 で確認済み)
constexpr wchar_t kItemRotX[] = L"X軸回転";
constexpr wchar_t kItemRotY[] = L"Y軸回転";
constexpr wchar_t kItemView[] = L"視点";

constexpr UINT WM_APP_EVENT = WM_APP + 1;    // wparam = EVENT_TYPE
constexpr UINT WM_APP_RENDERED = WM_APP + 2;  // フィルタが描き終えた (共有の内容を更新した)
constexpr int kBarHeight = 30;
constexpr int IDC_LIVE = 1001;
constexpr int IDC_STATUS = 1002;
constexpr int IDC_RESET_VIEW = 1003;
constexpr UINT_PTR kPlayTimer = 1;      // 再生中に現在のフレームを追いかけるタイマー
constexpr UINT kPlayTimerMs = 15;

//---------------------------------------------------------------------
//	ログ
//---------------------------------------------------------------------
LOG_HANDLE* g_logger = nullptr;
ComPtr<IDWriteFactory2> g_dwrite;

void log_info(const std::wstring& message) {
    if (g_logger && g_logger->info) g_logger->info(g_logger, message.c_str());
}
void log_warn(const std::wstring& message) {
    if (g_logger && g_logger->warn) g_logger->warn(g_logger, message.c_str());
}

template <typename... Args>
std::wstring format(const wchar_t* fmt, Args... args) {
    wchar_t buf[2048];
    std::swprintf(buf, std::size(buf), fmt, args...);
    return buf;
}

//---------------------------------------------------------------------
//	フィルタとウィンドウで共有するもの
//---------------------------------------------------------------------
// 汎用データ項目「視点」の中身 (オブジェクトに保存される。B1.5 と同じ形)
struct ViewData {
    int version = 1;
    float yaw = 0.0f;
    float pitch = 0.0f;
    float distance = 1024.0f;
};

// 文字列から作ったメッシュ。文字アニメはこれを元にフレームごとに頂点を動かす
struct MeshSource {
    std::vector<GpuVertex> rest;  // 動かしていない頂点
    std::shared_ptr<const TextMesh> mesh;
    std::u32string text;
};

// フィルタが描いた内容 (フレームごと)。ウィンドウはこれを同じシェーダで描く。
// 頂点そのものはフレームごとに持たず (メモリを食うため)、元のメッシュと文字アニメの進み具合を持つ
struct RenderedObject {
    std::shared_ptr<const MeshSource> source;
    std::uint64_t version = 0;  // 全インスタンスで一意 (頂点バッファのキャッシュ判定用)
    bool animated = false;      // 文字アニメあり
    TextAnimParams anim;
    float progress = 1.0f;
    float rx = 0.0f, ry = 0.0f, rz = 0.0f;
    ViewData view;
    MeshMaterials materials;  // 文字と縁取りごとの質感
    float exposure = 1.0f;
    std::shared_ptr<const EnvMips> environment;  // 映り込みの環境 (null = スタジオ)
    float env_intensity = 1.0f;
    float env_rotation = 0.0f;
    float key_light = 1.0f;
    BloomParams bloom;
    GlintParams glint;
    ShineParams shine;
    float shine_center = 0.0f;
    SurfacePatterns patterns{};  // 傷や模様
    ColorGradient gradient;      // 多色グラデーション
    std::array<ColorGradient, kMaxBorderLayers> border_gradients{};  // 縁取りごとのグラデーション
    LetterMaterials letter_materials{};       // 文字ごとの質感
    std::vector<std::uint8_t> letter_ids;     // 文字列での位置ごとの番号 (letter_material_ids)
    IridescenceParams iridescence;  // 虹色の映り込み
    TextGlowParams text_glow;       // 文字本体の発光 (点滅を掛けた後の強さ)
    DropShadowParams shadow;        // 文字の影
    AoParams ao;                    // すき間の陰り
    DofParams dof;                  // 被写界深度
    SideGrooveParams side_groove;   // 側面の溝
    std::array<Vec2, kMaxBorderLayers + 1> side_z{};  // 側面の奥行きの範囲 (TextMesh::side_z)
    bool culling = true;
    int out_width = 1920, out_height = 1080;
};

// オブジェクトごと・シーンのフレームごとに覚える。再生中は本体が表示より先のフレームを描く (先読み) ことがあり、
// 「最後に描いたフレーム」を見せるとエディタが先へ進んでしまうため、エディタは表示中のフレームの内容を引く
constexpr std::size_t kMaxRememberedFrames = 4000;
struct ObjectFrames {
    std::map<int, RenderedObject> frames;  // キー = シーン基準のフレーム番号
    int last_frame = 0;                    // 最後に描いたフレーム
};
std::mutex g_registry_mutex;
std::map<OBJECT_HANDLE, ObjectFrames> g_registry;

void remember_frame(OBJECT_HANDLE handle, int frame, const RenderedObject& r) {
    const std::lock_guard lock(g_registry_mutex);
    ObjectFrames& of = g_registry[handle];
    of.frames[frame] = r;
    of.last_frame = frame;
    // 多くなりすぎたら、いま描いたフレームから遠い方から捨てる
    while (of.frames.size() > kMaxRememberedFrames) {
        const auto first = of.frames.begin();
        const auto last = std::prev(of.frames.end());
        if (frame - first->first > last->first - frame) {
            of.frames.erase(first);
        } else {
            of.frames.erase(last);
        }
    }
}

// frame に一番近いフレームの内容 (frame < 0 なら最後に描いたもの)
bool find_frame(OBJECT_HANDLE handle, int frame, RenderedObject& out) {
    const std::lock_guard lock(g_registry_mutex);
    const auto it = g_registry.find(handle);
    if (it == g_registry.end() || it->second.frames.empty()) return false;
    const auto& frames = it->second.frames;
    if (frame < 0) frame = it->second.last_frame;
    auto hit = frames.lower_bound(frame);
    if (hit == frames.end()) {
        hit = std::prev(frames.end());
    } else if (hit->first != frame && hit != frames.begin()) {
        const auto before = std::prev(hit);
        if (frame - before->first <= hit->first - frame) hit = before;
    }
    out = hit->second;
    return true;
}
std::atomic<std::uint64_t> g_mesh_version{0};
HWND g_window = nullptr;
EDIT_HANDLE* g_edit = nullptr;
std::thread g_env_warmup;  // 既定の環境マップを先に作っておく (最初の描画で止まらないように)

// 文字アニメをかけた頂点の作り置き (フィルタはインスタンスごと、ウィンドウは 1 つ)
struct AnimCache {
    const MeshSource* source = nullptr;
    std::wstring key;
    std::vector<GpuVertex> vertices;
    std::vector<win::TranslucentRange> translucent;  // 半透明の文字 (文字アニメの不透明度)
    std::uint64_t version = 0;
};

std::wstring anim_key(const RenderedObject& r) {
    const TextAnimParams& a = r.anim;
    const AnimTransform& t = a.transform;
    wchar_t buf[512];
    std::swprintf(buf, std::size(buf),
                  L"%llu|%d|%d|%d|%d|%.5f|%u|%.4f,%.4f,%.4f|%.4f,%.4f,%.4f|%.5f,%.5f,%.5f|%.5f|%.4f,%.4f,%.4f|%.6f",
                  static_cast<unsigned long long>(r.version), static_cast<int>(a.unit), static_cast<int>(a.order),
                  static_cast<int>(a.direction), static_cast<int>(a.easing), static_cast<double>(a.overlap), a.seed,
                  static_cast<double>(t.position.x), static_cast<double>(t.position.y), static_cast<double>(t.position.z),
                  static_cast<double>(t.rotation_deg.x), static_cast<double>(t.rotation_deg.y),
                  static_cast<double>(t.rotation_deg.z), static_cast<double>(t.scale.x), static_cast<double>(t.scale.y),
                  static_cast<double>(t.scale.z), static_cast<double>(t.opacity), static_cast<double>(t.pivot.x),
                  static_cast<double>(t.pivot.y), static_cast<double>(t.pivot.z), static_cast<double>(r.progress));
    std::wstring key = buf;
    for (float c : a.custom_curve) {
        std::swprintf(buf, std::size(buf), L",%.5f", static_cast<double>(c));
        key += buf;
    }
    return key;
}

// 描く頂点と、頂点バッファのキャッシュ判定用の版 (version) を決め、DrawItem にする
win::DrawItem resolve_draw_item(const RenderedObject& r, AnimCache& cache, const void* cache_key) {
    win::DrawItem item;
    item.cache_key = cache_key;
    item.world = make_transform(rotation_xyz(r.rx, r.ry, r.rz), {});
    item.version = r.version;
    if (!r.source) return item;
    const MeshSource& src = *r.source;
    // 文字アニメなし、または動き終わり (登場の最後・退場の前) なら元の頂点
    const bool at_rest = !r.animated || !src.mesh ||
                         (r.anim.direction == AnimDirection::In ? r.progress >= 1.0f : r.progress <= 0.0f);
    if (at_rest) {
        item.vertices = &src.rest;
        return item;
    }
    std::wstring key = anim_key(r);
    if (cache.source != &src || cache.key != key) {
        cache.vertices = win::to_gpu_vertices(animate_text_mesh_layered(*src.mesh, src.text, r.anim, r.progress),
                                              cache.translucent);
        cache.source = &src;
        cache.key = std::move(key);
        cache.version = ++g_mesh_version;
    }
    item.version = cache.version;
    item.vertices = &cache.vertices;
    item.translucent = &cache.translucent;
    return item;
}

//---------------------------------------------------------------------
//	メディアオブジェクト「3Dテキスト（質感）」
//---------------------------------------------------------------------
FILTER_ITEM_SELECT::ITEM align_list[] = {
    {L"左揃え", static_cast<int>(Align::Left)},
    {L"中央揃え", static_cast<int>(Align::Center)},
    {L"右揃え", static_cast<int>(Align::Right)},
    {nullptr, 0},
};
FILTER_ITEM_SELECT::ITEM bevel_profile_list[] = {
    {L"丸み", static_cast<int>(BevelProfile::Round)},
    {L"平ら", static_cast<int>(BevelProfile::Flat)},
    {L"くぼみ", static_cast<int>(BevelProfile::Concave)},
    {L"階段", static_cast<int>(BevelProfile::Step)},
    {L"二段面取り", static_cast<int>(BevelProfile::Double)},
    {L"S字", static_cast<int>(BevelProfile::Ogee)},
    {L"溝", static_cast<int>(BevelProfile::Groove)},
    {L"玉縁", static_cast<int>(BevelProfile::Bead)},
    {nullptr, 0},
};
FILTER_ITEM_SELECT::ITEM bevel_sides_list[] = {
    {L"前面のみ", static_cast<int>(BevelSides::Front)},
    {L"前後", static_cast<int>(BevelSides::Both)},
    {nullptr, 0},
};
FILTER_ITEM_SELECT::ITEM msaa_list[] = {
    {L"なし", 1}, {L"2倍", 2}, {L"4倍", 4}, {L"8倍", 8}, {nullptr, 0},
};
// 高品質の縮小 (SSAA): 縦横 k 倍の大きさで描いて k×k の平均で縮める
FILTER_ITEM_SELECT::ITEM ssaa_list[] = {
    {L"なし", 1}, {L"2×2", 2}, {L"3×3", 3}, {nullptr, 0},
};

auto text_item = FILTER_ITEM_TEXT(L"テキスト", L"大当り");
auto font_item = FILTER_ITEM_FONT(L"フォント", L"MS UI Gothic");
auto size_item = FILTER_ITEM_TRACK(L"サイズ", 200.0, 1.0, 2000.0, 0.1);
auto letter_spacing_item = FILTER_ITEM_TRACK(L"字間", 0.0, -500.0, 500.0, 0.1);
auto line_spacing_item = FILTER_ITEM_TRACK(L"行間", 0.0, -500.0, 500.0, 0.1);
auto align_item = FILTER_ITEM_SELECT(L"揃え", static_cast<int>(Align::Center), align_list);

auto group_shape = FILTER_ITEM_GROUP(L"形");
auto depth_item = FILTER_ITEM_TRACK(L"奥行き", 40.0, 0.0, 2000.0, 0.1);
auto bevel_profile_item = FILTER_ITEM_SELECT(L"ベベルの形", static_cast<int>(BevelProfile::Round), bevel_profile_list);
auto bevel_sides_item = FILTER_ITEM_SELECT(L"ベベルの向き", static_cast<int>(BevelSides::Front), bevel_sides_list);
auto bevel_width_item = FILTER_ITEM_TRACK(L"ベベルの幅", 6.0, 0.0, 200.0, 0.1);
auto bevel_depth_item = FILTER_ITEM_TRACK(L"ベベルの深さ", 6.0, 0.0, 1000.0, 0.1);
// 段数 0 = 自動 (「ベベルの精度」と形・幅・深さから決める)。1 以上はその段数 (階段は段の数)
auto bevel_segments_item = FILTER_ITEM_TRACK(L"ベベルの段数", 0.0, 0.0, static_cast<double>(kMaxBevelSegments), 1.0, L"自動");
// ベベルの精度: 文字と縁取りのすべてのベベルの段数 (自動のとき) と、文字の曲線を折れ線にする細かさ
FILTER_ITEM_SELECT::ITEM bevel_quality_list[] = {
    {L"標準", static_cast<int>(BevelQuality::Standard)},
    {L"高", static_cast<int>(BevelQuality::High)},
    {L"最高", static_cast<int>(BevelQuality::Highest)},
    {nullptr, 0},
};
auto bevel_quality_item = FILTER_ITEM_SELECT(L"ベベルの精度", static_cast<int>(BevelQuality::High), bevel_quality_list);

auto group_material = FILTER_ITEM_GROUP(L"質感");
// 前面とベベルは同じ質感 (12/08 ゆむさんの要望で統合)
auto face_material_item = FILTER_ITEM_SELECT(L"前面・ベベルの質感", 0, win::kMaterialPresetItems);
auto side_material_item = FILTER_ITEM_SELECT(L"側面の質感", 0, win::kMaterialPresetItems);
auto roughness_item = FILTER_ITEM_TRACK(L"粗さの倍率(%)", 100.0, 0.0, 400.0, 1.0);

// 多色グラデーション (前面・ベベル。「当てる所」で側面・縁取りにも)。core/include/text3d/gradient.hpp
auto gradient_enable_item = FILTER_ITEM_CHECK(L"グラデーション", false);
// 色の数は 1〜8、位置つき (0〜100%)。既定は 上 白 → 中 黄 → 下 橙 (銀に掛けると金のグラデーション)
FILTER_ITEM_COLOR_LIST<kMaxGradientStops> make_gradient_colors_item(LPCWSTR name) {
    FILTER_ITEM_COLOR_LIST<kMaxGradientStops> item(name, FILTER_ITEM_COLOR_LIST_FLAG::USE_POSITION,
                                                   PIXEL_RGBA::FROM_CODE(0xfffff0), PIXEL_RGBA::FROM_CODE(0xffd040),
                                                   PIXEL_RGBA::FROM_CODE(0xff7020));
    item.value[0].position = 0;
    item.value[1].position = 5000;
    item.value[2].position = 10000;
    return item;
}
FILTER_ITEM_COLOR_LIST<kMaxGradientStops> gradient_colors_item = make_gradient_colors_item(L"グラデーションの色");
FILTER_ITEM_SELECT::ITEM gradient_blend_list[] = {
    {L"質感の色に掛ける", static_cast<int>(GradientBlend::Multiply)},
    {L"質感の色を置き換える", static_cast<int>(GradientBlend::Replace)},
    {nullptr, 0},
};
FILTER_ITEM_SELECT::ITEM gradient_range_list[] = {
    {L"文字列全体", static_cast<int>(GradientRange::Whole)},
    {L"文字ごと", static_cast<int>(GradientRange::PerGlyph)},
    {nullptr, 0},
};
FILTER_ITEM_SELECT::ITEM gradient_target_list[] = {
    {L"文字の前面とベベル", static_cast<int>(GradientTarget::TextFrontBevel)},
    {L"文字の前面・ベベル・側面", static_cast<int>(GradientTarget::TextWithSide)},
    {L"文字の側面", static_cast<int>(GradientTarget::TextSide)},
    {L"文字と縁取りの前面・ベベル・側面", static_cast<int>(GradientTarget::AllWithSide)},
    {nullptr, 0},
};
auto gradient_blend_item = FILTER_ITEM_SELECT(L"グラデーションの塗り方", 0, gradient_blend_list);
auto gradient_range_item = FILTER_ITEM_SELECT(L"グラデーションの範囲", 0, gradient_range_list);
auto gradient_angle_item = FILTER_ITEM_TRACK(L"グラデーションの角度", 0.0, -360.0, 360.0, 0.01);
auto gradient_target_item = FILTER_ITEM_SELECT(L"グラデーションの当てる所", 0, gradient_target_list);
// グラデーションを使わないときは設定を隠す
FILTER_ITEM_HIDE_RULE gradient_hide_rules[] = {
    FILTER_ITEM_HIDE_RULE(L"グラデーションの色", L"グラデーション", FILTER_ITEM_HIDE_RULE::OPERATOR::EQUAL, 0),
    FILTER_ITEM_HIDE_RULE(L"グラデーションの塗り方", L"グラデーション", FILTER_ITEM_HIDE_RULE::OPERATOR::EQUAL, 0),
    FILTER_ITEM_HIDE_RULE(L"グラデーションの範囲", L"グラデーション", FILTER_ITEM_HIDE_RULE::OPERATOR::EQUAL, 0),
    FILTER_ITEM_HIDE_RULE(L"グラデーションの角度", L"グラデーション", FILTER_ITEM_HIDE_RULE::OPERATOR::EQUAL, 0),
    FILTER_ITEM_HIDE_RULE(L"グラデーションの当てる所", L"グラデーション", FILTER_ITEM_HIDE_RULE::OPERATOR::EQUAL, 0),
};

// 文字ごとの質感 (「確」だけ赤金など)。core/include/text3d/letter_material.hpp。文字そのものの面だけ変える
FILTER_ITEM_SELECT::ITEM letter_select_list[] = {
    {L"使わない", static_cast<int>(LetterSelect::None)},
    {L"文字で指定", static_cast<int>(LetterSelect::Characters)},
    {L"何文字目で指定", static_cast<int>(LetterSelect::Positions)},
    {nullptr, 0},
};
struct LetterMaterialItems {
    FILTER_ITEM_GROUP group;
    FILTER_ITEM_SELECT select;
    FILTER_ITEM_TEXT spec;  // 「文字で指定」なら変える文字 (例: 確)、「何文字目で指定」なら 1,3-5
    FILTER_ITEM_SELECT face;
    FILTER_ITEM_SELECT side;
    FILTER_ITEM_COLOR color;
    FILTER_ITEM_CHECK gradient;  // 文字のグラデーションも掛ける
    FILTER_ITEM_HIDE_RULE hide_items[5];  // 「使わない」なら残りを隠す
};
#define TEXT3D_LETTER_ITEMS(N)                                                                                          \
    LetterMaterialItems {                                                                                               \
        FILTER_ITEM_GROUP(L"文字の質感" #N, false), FILTER_ITEM_SELECT(L"文字の質感" #N L"::指定", 0, letter_select_list), \
            FILTER_ITEM_TEXT(L"文字の質感" #N L"::対象", L""),                                                          \
            FILTER_ITEM_SELECT(L"文字の質感" #N L"::前面・ベベルの質感", static_cast<int>(MaterialPreset::RedMetal),   \
                               win::kMaterialPresetItems),                                                              \
            FILTER_ITEM_SELECT(L"文字の質感" #N L"::側面の質感", static_cast<int>(MaterialPreset::Gold),               \
                               win::kMaterialPresetItems),                                                              \
            FILTER_ITEM_COLOR(L"文字の質感" #N L"::色", 0xffffff),                                                       \
            FILTER_ITEM_CHECK(L"文字の質感" #N L"::グラデーションも掛ける", false), {                                    \
            FILTER_ITEM_HIDE_RULE(L"文字の質感" #N L"::対象", L"文字の質感" #N L"::指定", FILTER_ITEM_HIDE_RULE::OPERATOR::EQUAL, 0), \
            FILTER_ITEM_HIDE_RULE(L"文字の質感" #N L"::前面・ベベルの質感", L"文字の質感" #N L"::指定", FILTER_ITEM_HIDE_RULE::OPERATOR::EQUAL, 0), \
            FILTER_ITEM_HIDE_RULE(L"文字の質感" #N L"::側面の質感", L"文字の質感" #N L"::指定", FILTER_ITEM_HIDE_RULE::OPERATOR::EQUAL, 0), \
            FILTER_ITEM_HIDE_RULE(L"文字の質感" #N L"::色", L"文字の質感" #N L"::指定", FILTER_ITEM_HIDE_RULE::OPERATOR::EQUAL, 0), \
            FILTER_ITEM_HIDE_RULE(L"文字の質感" #N L"::グラデーションも掛ける", L"文字の質感" #N L"::指定", FILTER_ITEM_HIDE_RULE::OPERATOR::EQUAL, 0) \
        }                                                                                                               \
    }
LetterMaterialItems letter_items[kMaxLetterMaterials] = {TEXT3D_LETTER_ITEMS(1), TEXT3D_LETTER_ITEMS(2),
                                                         TEXT3D_LETTER_ITEMS(3)};
#undef TEXT3D_LETTER_ITEMS

// 縁取り: 「縁取りの数」で使う本数を選び、使わない縁取りのグループは隠す (FILTER_ITEM_HIDE_RULE)
FILTER_ITEM_SELECT::ITEM border_count_list[] = {
    {L"なし", 0}, {L"1本", 1}, {L"2本", 2}, {L"3本", 3}, {L"4本", 4}, {nullptr, 0},
};
FILTER_ITEM_SELECT::ITEM border_join_list[] = {
    {L"丸い", static_cast<int>(BorderJoin::Round)},
    {L"とがった", static_cast<int>(BorderJoin::Miter)},
    {L"平ら", static_cast<int>(BorderJoin::Square)},
    {nullptr, 0},
};
constexpr wchar_t kItemBorderCount[] = L"縁取りの数";
auto group_border = FILTER_ITEM_GROUP(L"縁取り");
auto border_count_item = FILTER_ITEM_SELECT(kItemBorderCount, 1, border_count_list);
auto border_join_item = FILTER_ITEM_SELECT(L"縁取りの角", static_cast<int>(BorderJoin::Round), border_join_list);

// 縁取りのグラデーションの当てる所 (core の border_gradient_slot_mask に渡す GradientTarget)
FILTER_ITEM_SELECT::ITEM border_gradient_target_list[] = {
    {L"前面とベベル", static_cast<int>(GradientTarget::TextFrontBevel)},
    {L"前面・ベベル・側面", static_cast<int>(GradientTarget::TextWithSide)},
    {L"側面", static_cast<int>(GradientTarget::TextSide)},
    {nullptr, 0},
};
constexpr int kBorderGradientTargetCount = 3;

// 1 本分の項目。設定名は「縁取りN::太さ」の形 (画面には「太さ」と出る)
struct BorderItems {
    FILTER_ITEM_GROUP group;
    FILTER_ITEM_TRACK width;
    FILTER_ITEM_TRACK step_back;
    FILTER_ITEM_TRACK thickness;
    FILTER_ITEM_TRACK bevel;
    FILTER_ITEM_SELECT bevel_profile;  // ベベルの形 (文字の「ベベルの形」と同じ一覧)
    FILTER_ITEM_SELECT material;
    FILTER_ITEM_COLOR color;
    FILTER_ITEM_TRACK glow;  // 発光 (%): 色 × この割合の明るさで光る (ネオンの縁)。ブルームでにじむ
    // 縁取りごとのグラデーション (文字のグラデーションとは別。範囲はこの縁取りの外接矩形)
    FILTER_ITEM_CHECK gradient;
    FILTER_ITEM_COLOR_LIST<kMaxGradientStops> gradient_colors;
    FILTER_ITEM_SELECT gradient_blend;
    FILTER_ITEM_TRACK gradient_angle;
    FILTER_ITEM_SELECT gradient_target;
    FILTER_ITEM_HIDE_RULE hide;  // まとまり (グループ) を隠す
    // 項目も 1 つずつ隠す (実機ではグループを隠しても中の項目が残ったため。12/07 ゆむさん報告)
    FILTER_ITEM_HIDE_RULE hide_items[13];
    // グラデーションを使わないときはその設定を隠す
    FILTER_ITEM_HIDE_RULE gradient_hide[4];
};
#define TEXT3D_BORDER_ITEMS(N, WIDTH, MATERIAL, COLOR)                                                          \
    BorderItems {                                                                                               \
        FILTER_ITEM_GROUP(L"縁取り" #N), FILTER_ITEM_TRACK(L"縁取り" #N L"::太さ", WIDTH, 0.0, 200.0, 0.1),    \
            FILTER_ITEM_TRACK(L"縁取り" #N L"::奥ずらし", 2.0, 0.0, 500.0, 0.1),                                \
            FILTER_ITEM_TRACK(L"縁取り" #N L"::厚み", 0.0, 0.0, 2000.0, 0.1, L"文字と同じ"),                   \
            FILTER_ITEM_TRACK(L"縁取り" #N L"::ベベル", 2.0, 0.0, 100.0, 0.1, L"なし"),                          \
            FILTER_ITEM_SELECT(L"縁取り" #N L"::ベベルの形", static_cast<int>(BevelProfile::Round), bevel_profile_list), \
            FILTER_ITEM_SELECT(L"縁取り" #N L"::質感", static_cast<int>(MATERIAL), win::kMaterialPresetItems), \
            FILTER_ITEM_COLOR(L"縁取り" #N L"::色", COLOR),                                                      \
            FILTER_ITEM_TRACK(L"縁取り" #N L"::発光(%)", 0.0, 0.0, 1000.0, 0.1),                                 \
            FILTER_ITEM_CHECK(L"縁取り" #N L"::グラデーション", false),                                          \
            make_gradient_colors_item(L"縁取り" #N L"::グラデーションの色"),                                     \
            FILTER_ITEM_SELECT(L"縁取り" #N L"::グラデーションの塗り方", 0, gradient_blend_list),                \
            FILTER_ITEM_TRACK(L"縁取り" #N L"::グラデーションの角度", 0.0, -360.0, 360.0, 0.01),                 \
            FILTER_ITEM_SELECT(L"縁取り" #N L"::グラデーションの当てる所", 0, border_gradient_target_list),      \
            FILTER_ITEM_HIDE_RULE(L"縁取り" #N, kItemBorderCount, FILTER_ITEM_HIDE_RULE::OPERATOR::LESS, N),     \
            {FILTER_ITEM_HIDE_RULE(L"縁取り" #N L"::太さ", kItemBorderCount, FILTER_ITEM_HIDE_RULE::OPERATOR::LESS, N), \
             FILTER_ITEM_HIDE_RULE(L"縁取り" #N L"::奥ずらし", kItemBorderCount, FILTER_ITEM_HIDE_RULE::OPERATOR::LESS, N), \
             FILTER_ITEM_HIDE_RULE(L"縁取り" #N L"::厚み", kItemBorderCount, FILTER_ITEM_HIDE_RULE::OPERATOR::LESS, N), \
             FILTER_ITEM_HIDE_RULE(L"縁取り" #N L"::ベベル", kItemBorderCount, FILTER_ITEM_HIDE_RULE::OPERATOR::LESS, N), \
             FILTER_ITEM_HIDE_RULE(L"縁取り" #N L"::ベベルの形", kItemBorderCount, FILTER_ITEM_HIDE_RULE::OPERATOR::LESS, N), \
             FILTER_ITEM_HIDE_RULE(L"縁取り" #N L"::質感", kItemBorderCount, FILTER_ITEM_HIDE_RULE::OPERATOR::LESS, N), \
             FILTER_ITEM_HIDE_RULE(L"縁取り" #N L"::色", kItemBorderCount, FILTER_ITEM_HIDE_RULE::OPERATOR::LESS, N), \
             FILTER_ITEM_HIDE_RULE(L"縁取り" #N L"::発光(%)", kItemBorderCount, FILTER_ITEM_HIDE_RULE::OPERATOR::LESS, N), \
             FILTER_ITEM_HIDE_RULE(L"縁取り" #N L"::グラデーション", kItemBorderCount, FILTER_ITEM_HIDE_RULE::OPERATOR::LESS, N), \
             FILTER_ITEM_HIDE_RULE(L"縁取り" #N L"::グラデーションの色", kItemBorderCount, FILTER_ITEM_HIDE_RULE::OPERATOR::LESS, N), \
             FILTER_ITEM_HIDE_RULE(L"縁取り" #N L"::グラデーションの塗り方", kItemBorderCount, FILTER_ITEM_HIDE_RULE::OPERATOR::LESS, N), \
             FILTER_ITEM_HIDE_RULE(L"縁取り" #N L"::グラデーションの角度", kItemBorderCount, FILTER_ITEM_HIDE_RULE::OPERATOR::LESS, N), \
             FILTER_ITEM_HIDE_RULE(L"縁取り" #N L"::グラデーションの当てる所", kItemBorderCount, FILTER_ITEM_HIDE_RULE::OPERATOR::LESS, N)}, \
            {FILTER_ITEM_HIDE_RULE(L"縁取り" #N L"::グラデーションの色", L"縁取り" #N L"::グラデーション", FILTER_ITEM_HIDE_RULE::OPERATOR::EQUAL, 0), \
             FILTER_ITEM_HIDE_RULE(L"縁取り" #N L"::グラデーションの塗り方", L"縁取り" #N L"::グラデーション", FILTER_ITEM_HIDE_RULE::OPERATOR::EQUAL, 0), \
             FILTER_ITEM_HIDE_RULE(L"縁取り" #N L"::グラデーションの角度", L"縁取り" #N L"::グラデーション", FILTER_ITEM_HIDE_RULE::OPERATOR::EQUAL, 0), \
             FILTER_ITEM_HIDE_RULE(L"縁取り" #N L"::グラデーションの当てる所", L"縁取り" #N L"::グラデーション", FILTER_ITEM_HIDE_RULE::OPERATOR::EQUAL, 0)} \
    }
// 既定は遊技文字の定番に寄せた 黒 → 紫 → 緑 → 黒
BorderItems border_items[kMaxBorderLayers] = {
    TEXT3D_BORDER_ITEMS(1, 8.0, MaterialPreset::BlackPlastic, 0xffffff),
    TEXT3D_BORDER_ITEMS(2, 6.0, MaterialPreset::Silver, 0xa040ff),
    TEXT3D_BORDER_ITEMS(3, 6.0, MaterialPreset::GreenMetal, 0xffffff),
    TEXT3D_BORDER_ITEMS(4, 6.0, MaterialPreset::BlackPlastic, 0xffffff),
};
#undef TEXT3D_BORDER_ITEMS

auto group_light = FILTER_ITEM_GROUP(L"ライティング");
auto exposure_item = FILTER_ITEM_TRACK(L"露出", 1.0, 0.0, 8.0, 0.01);
// 金属に映り込む周囲の景色。「画像ファイル」なら正距円筒 (横:縦 = 2:1) の画像を読む
constexpr int kEnvKindFile = kEnvPresetCount;
FILTER_ITEM_SELECT::ITEM env_kind_list[] = {
    {L"スタジオ", static_cast<int>(EnvPreset::Studio)},
    {L"暖色スタジオ", static_cast<int>(EnvPreset::Warm)},
    {L"ネオン", static_cast<int>(EnvPreset::Neon)},
    {L"屋外", static_cast<int>(EnvPreset::Sky)},
    {L"黒バック", static_cast<int>(EnvPreset::Dark)},
    {L"画像ファイル", kEnvKindFile},
    {nullptr, 0},
};
auto env_kind_item = FILTER_ITEM_SELECT(L"環境の種類", static_cast<int>(EnvPreset::Studio), env_kind_list);
auto env_file_item = FILTER_ITEM_FILE(L"環境の画像", L"",
                                      L"環境の画像 (*.hdr;*.png;*.jpg;*.jpeg;*.bmp)\0*.hdr;*.png;*.jpg;*.jpeg;*.bmp\0");
auto env_file_hide = FILTER_ITEM_HIDE_RULE(L"環境の画像", L"環境の種類", FILTER_ITEM_HIDE_RULE::OPERATOR::NOT_EQUAL, kEnvKindFile);
auto env_intensity_item = FILTER_ITEM_TRACK(L"環境の明るさ", 1.0, 0.0, 8.0, 0.01);
auto env_rotation_item = FILTER_ITEM_TRACK(L"環境の回転", 0.0, -3600.0, 3600.0, 0.1);
auto key_light_item = FILTER_ITEM_TRACK(L"キーライト", 1.0, 0.0, 8.0, 0.01);

// ブルーム: しきい値より明るい所 (発光する縁・強いハイライト) が周りににじむ
auto group_bloom = FILTER_ITEM_GROUP(L"ブルーム", false);
auto bloom_intensity_item = FILTER_ITEM_TRACK(L"ブルーム::強さ(%)", 0.0, 0.0, 1000.0, 0.1, L"なし");
auto bloom_threshold_item = FILTER_ITEM_TRACK(L"ブルーム::しきい値", 1.0, 0.0, 10.0, 0.01);
auto bloom_scatter_item = FILTER_ITEM_TRACK(L"ブルーム::広がり(%)", 70.0, 0.0, 100.0, 0.1);

// グリント: 強いハイライトから星形に伸びる光の筋
auto group_glint = FILTER_ITEM_GROUP(L"グリント", false);
auto glint_intensity_item = FILTER_ITEM_TRACK(L"グリント::強さ(%)", 0.0, 0.0, 5000.0, 0.1, L"なし");
auto glint_threshold_item = FILTER_ITEM_TRACK(L"グリント::しきい値", 2.0, 0.0, 20.0, 0.01);
auto glint_rays_item = FILTER_ITEM_TRACK(L"グリント::本数", 4.0, 2.0, 16.0, 1.0);
auto glint_angle_item = FILTER_ITEM_TRACK(L"グリント::角度", 45.0, -360.0, 360.0, 0.1);
auto glint_length_item = FILTER_ITEM_TRACK(L"グリント::長さ(%)", 10.0, 0.0, 50.0, 0.01);
auto glint_spacing_item = FILTER_ITEM_TRACK(L"グリント::間隔(%)", 5.0, 0.0, 12.0, 0.01, L"間引かない");

// シャイン: 文字の上を流れる光の帯。「流れる時間」が 0 なら「位置」で動かす (トラックバーに移動を付ける)
FILTER_ITEM_SELECT::ITEM shine_target_list[] = {
    {L"文字の前面とベベル", static_cast<int>(ShineTarget::TextFrontBevel)},
    {L"文字と縁取りの前面とベベル", static_cast<int>(ShineTarget::AllFrontBevel)},
    {L"すべての面", static_cast<int>(ShineTarget::Everything)},
    {nullptr, 0},
};
auto group_shine = FILTER_ITEM_GROUP(L"シャイン", false);
auto shine_strength_item = FILTER_ITEM_TRACK(L"シャイン::強さ(%)", 0.0, 0.0, 2000.0, 0.1, L"なし");
auto shine_position_item = FILTER_ITEM_TRACK(L"シャイン::位置(%)", 50.0, -50.0, 150.0, 0.01);
auto shine_duration_item = FILTER_ITEM_TRACK(L"シャイン::流れる時間(秒)", 0.0, 0.0, 100.0, 0.01, L"位置で指定");
auto shine_delay_item = FILTER_ITEM_TRACK(L"シャイン::開始(秒)", 0.0, 0.0, 1000.0, 0.01);
auto shine_interval_item = FILTER_ITEM_TRACK(L"シャイン::間隔(秒)", 0.0, 0.0, 100.0, 0.01, L"1回だけ");
auto shine_angle_item = FILTER_ITEM_TRACK(L"シャイン::角度", 30.0, -90.0, 90.0, 0.1);
auto shine_width_item = FILTER_ITEM_TRACK(L"シャイン::幅", 60.0, 0.0, 2000.0, 0.1);
auto shine_softness_item = FILTER_ITEM_TRACK(L"シャイン::ぼかし(%)", 60.0, 0.0, 100.0, 0.1);
auto shine_color_item = FILTER_ITEM_COLOR(L"シャイン::色", 0xffffff);
auto shine_target_item = FILTER_ITEM_SELECT(L"シャイン::当てる所", static_cast<int>(ShineTarget::TextFrontBevel), shine_target_list);

// 傷や模様 (core/include/text3d/surface_pattern.hpp)。2 つまで重ねられる。
//   凹凸 (ヘアライン・傷・梨地) は法線を傾けて質感の映り込みを乱す。柄 (縞・市松・水玉・六角) は質感の色を「色」に近づける
FILTER_ITEM_SELECT::ITEM pattern_type_list[] = {
    {L"なし", static_cast<int>(PatternType::None)},       {L"ヘアライン", static_cast<int>(PatternType::Hairline)},
    {L"傷", static_cast<int>(PatternType::Scratch)},      {L"梨地", static_cast<int>(PatternType::Satin)},
    {L"縞", static_cast<int>(PatternType::Stripe)},       {L"市松", static_cast<int>(PatternType::Checker)},
    {L"水玉", static_cast<int>(PatternType::Dot)},        {L"六角", static_cast<int>(PatternType::Hex)},
    {nullptr, 0},
};
static_assert(std::size(pattern_type_list) == kPatternTypeCount + 1, "PatternType と合わせる");
FILTER_ITEM_SELECT::ITEM pattern_target_list[] = {
    {L"文字の前面", static_cast<int>(PatternTarget::TextFront)},
    {L"文字のベベル", static_cast<int>(PatternTarget::TextBevel)},
    {L"文字の側面", static_cast<int>(PatternTarget::TextSide)},
    {L"文字のすべての面", static_cast<int>(PatternTarget::TextAll)},
    {L"縁取り1", static_cast<int>(PatternTarget::Border1)},
    {L"縁取り2", static_cast<int>(PatternTarget::Border2)},
    {L"縁取り3", static_cast<int>(PatternTarget::Border3)},
    {L"縁取り4", static_cast<int>(PatternTarget::Border4)},
    {L"すべての縁取り", static_cast<int>(PatternTarget::BordersAll)},
    {L"文字と縁取りのすべて", static_cast<int>(PatternTarget::Everything)},
    {nullptr, 0},
};
static_assert(std::size(pattern_target_list) == static_cast<std::size_t>(PatternTarget::Count) + 1, "PatternTarget と合わせる");
struct PatternItems {
    FILTER_ITEM_GROUP group;
    FILTER_ITEM_SELECT type;
    FILTER_ITEM_SELECT target;
    FILTER_ITEM_TRACK strength;
    FILTER_ITEM_TRACK scale;
    FILTER_ITEM_TRACK angle;
    FILTER_ITEM_COLOR color;
    // 種類が「なし」なら残りを隠す。色は柄 (縞〜六角) のときだけ見せる
    FILTER_ITEM_HIDE_RULE hide_items[5];
};
#define TEXT3D_PATTERN_ITEMS(N)                                                                                         \
    PatternItems {                                                                                                      \
        FILTER_ITEM_GROUP(L"模様" #N, false), FILTER_ITEM_SELECT(L"模様" #N L"::種類", 0, pattern_type_list),          \
            FILTER_ITEM_SELECT(L"模様" #N L"::当てる所", 0, pattern_target_list),                                       \
            FILTER_ITEM_TRACK(L"模様" #N L"::強さ(%)", 50.0, 0.0, 100.0, 0.1),                                          \
            FILTER_ITEM_TRACK(L"模様" #N L"::大きさ(px)", 8.0, 0.1, 500.0, 0.1),                                        \
            FILTER_ITEM_TRACK(L"模様" #N L"::角度", 0.0, -360.0, 360.0, 0.01),                                          \
            FILTER_ITEM_COLOR(L"模様" #N L"::色", 0x202020), {                                                          \
            FILTER_ITEM_HIDE_RULE(L"模様" #N L"::当てる所", L"模様" #N L"::種類", FILTER_ITEM_HIDE_RULE::OPERATOR::EQUAL, 0), \
            FILTER_ITEM_HIDE_RULE(L"模様" #N L"::強さ(%)", L"模様" #N L"::種類", FILTER_ITEM_HIDE_RULE::OPERATOR::EQUAL, 0),  \
            FILTER_ITEM_HIDE_RULE(L"模様" #N L"::大きさ(px)", L"模様" #N L"::種類", FILTER_ITEM_HIDE_RULE::OPERATOR::EQUAL, 0), \
            FILTER_ITEM_HIDE_RULE(L"模様" #N L"::角度", L"模様" #N L"::種類", FILTER_ITEM_HIDE_RULE::OPERATOR::EQUAL, 0),    \
            FILTER_ITEM_HIDE_RULE(L"模様" #N L"::色", L"模様" #N L"::種類", FILTER_ITEM_HIDE_RULE::OPERATOR::LESS,          \
                                  static_cast<int>(PatternType::Stripe))                                                \
        }                                                                                                               \
    }
PatternItems pattern_items[kMaxSurfacePatterns] = {TEXT3D_PATTERN_ITEMS(1), TEXT3D_PATTERN_ITEMS(2)};
#undef TEXT3D_PATTERN_ITEMS

// 虹色の映り込み (薄膜干渉)。core/include/text3d/iridescence.hpp
// 当てる所: 0 = 文字の前面とベベル、1 以上 = PatternTarget (値 - 1)
FILTER_ITEM_SELECT::ITEM iridescence_target_list[] = {
    {L"文字の前面とベベル", 0},
    {L"文字の前面", 1 + static_cast<int>(PatternTarget::TextFront)},
    {L"文字のベベル", 1 + static_cast<int>(PatternTarget::TextBevel)},
    {L"文字の側面", 1 + static_cast<int>(PatternTarget::TextSide)},
    {L"文字のすべての面", 1 + static_cast<int>(PatternTarget::TextAll)},
    {L"縁取り1", 1 + static_cast<int>(PatternTarget::Border1)},
    {L"縁取り2", 1 + static_cast<int>(PatternTarget::Border2)},
    {L"縁取り3", 1 + static_cast<int>(PatternTarget::Border3)},
    {L"縁取り4", 1 + static_cast<int>(PatternTarget::Border4)},
    {L"すべての縁取り", 1 + static_cast<int>(PatternTarget::BordersAll)},
    {L"文字と縁取りのすべて", 1 + static_cast<int>(PatternTarget::Everything)},
    {nullptr, 0},
};
auto group_iridescence = FILTER_ITEM_GROUP(L"虹色の映り込み", false);
auto iri_strength_item = FILTER_ITEM_TRACK(L"虹色::強さ(%)", 0.0, 0.0, 100.0, 0.1, L"なし");
auto iri_thickness_item = FILTER_ITEM_TRACK(L"虹色::膜の厚さ(nm)", 400.0, 0.0, 2000.0, 1.0);
auto iri_variation_item = FILTER_ITEM_TRACK(L"虹色::厚さのむら(%)", 50.0, 0.0, 100.0, 0.1);
auto iri_scale_item = FILTER_ITEM_TRACK(L"虹色::むらの大きさ(px)", 60.0, 1.0, 2000.0, 0.1);
auto iri_target_item = FILTER_ITEM_SELECT(L"虹色::当てる所", 0, iridescence_target_list);

// 文字本体の発光: 面が自分で光る (ネオン管・電飾の文字)。100% を超えるとブルームでにじみ、グリントの星も出る
FILTER_ITEM_SELECT::ITEM glow_mode_list[] = {
    {L"指定の色", static_cast<int>(TextGlowColor::Fixed)},
    {L"面の色 (質感・グラデーション)", static_cast<int>(TextGlowColor::Surface)},
    {nullptr, 0},
};
auto group_text_glow = FILTER_ITEM_GROUP(L"文字の発光", false);
auto glow_strength_item = FILTER_ITEM_TRACK(L"発光::強さ(%)", 0.0, 0.0, 2000.0, 0.1, L"なし");
auto glow_mode_item = FILTER_ITEM_SELECT(L"発光::色の取り方", static_cast<int>(TextGlowColor::Fixed), glow_mode_list);
auto glow_color_item = FILTER_ITEM_COLOR(L"発光::色", 0xffa040);
auto glow_target_item = FILTER_ITEM_SELECT(L"発光::当てる所", 0, iridescence_target_list);
auto glow_pulse_speed_item = FILTER_ITEM_TRACK(L"発光::点滅の速さ(回/秒)", 0.0, 0.0, 30.0, 0.01, L"点滅しない");
auto glow_pulse_depth_item = FILTER_ITEM_TRACK(L"発光::点滅の深さ(%)", 60.0, 0.0, 100.0, 0.1);
// 影 (ドロップシャドウ): 描いた文字の形をずらし・ぼかして、後ろに置く
auto group_shadow = FILTER_ITEM_GROUP(L"影", false);
auto shadow_opacity_item = FILTER_ITEM_TRACK(L"影::濃さ(%)", 0.0, 0.0, 100.0, 0.1, L"なし");
auto shadow_color_item = FILTER_ITEM_COLOR(L"影::色", 0x000000);
auto shadow_distance_item = FILTER_ITEM_TRACK(L"影::距離(px)", 12.0, 0.0, 1000.0, 0.1);
auto shadow_angle_item = FILTER_ITEM_TRACK(L"影::向き(度)", 45.0, -360.0, 360.0, 0.1);
auto shadow_blur_item = FILTER_ITEM_TRACK(L"影::ぼかし(px)", 8.0, 0.0, 500.0, 0.1);

// すき間の陰り (AO): 縁取りの段差・奥ずらしの角・ベベルの谷を暗くする
auto group_ao = FILTER_ITEM_GROUP(L"すき間の陰り", false);
auto ao_strength_item = FILTER_ITEM_TRACK(L"陰り::強さ(%)", 0.0, 0.0, 100.0, 0.1, L"なし");
auto ao_radius_item = FILTER_ITEM_TRACK(L"陰り::範囲(px)", 24.0, 1.0, 500.0, 0.1);

// 側面の溝: 厚い側面をぐるっと回る細い線 (形は変えず、法線の傾きと暗さで描く)
FILTER_ITEM_SELECT::ITEM groove_target_list[] = {
    {L"文字と縁取りの側面", 0}, {L"文字の側面", 1}, {L"縁取りの側面", 2}, {L"縁取り1の側面", 3},
    {L"縁取り2の側面", 4},     {L"縁取り3の側面", 5}, {L"縁取り4の側面", 6}, {nullptr, 0},
};
auto group_groove = FILTER_ITEM_GROUP(L"側面の溝", false);
auto groove_count_item = FILTER_ITEM_TRACK(L"溝::本数", 0.0, 0.0, static_cast<double>(kMaxSideGrooves), 1.0, L"なし");
auto groove_width_item = FILTER_ITEM_TRACK(L"溝::幅(px)", 6.0, 0.1, 200.0, 0.1);
auto groove_depth_item = FILTER_ITEM_TRACK(L"溝::深さ(px)", 2.0, 0.0, 50.0, 0.1);
auto groove_dark_item = FILTER_ITEM_TRACK(L"溝::暗さ(%)", 60.0, 0.0, 100.0, 0.1);
auto groove_target_item = FILTER_ITEM_SELECT(L"溝::当てる所", 0, groove_target_list);

// 被写界深度 (DOF): ピントの位置から奥行きが離れた所をぼかす。ピントの位置は文字の中心 (視点の注視点) からのずれ
auto group_dof = FILTER_ITEM_GROUP(L"被写界深度", false);
auto dof_blur_item = FILTER_ITEM_TRACK(L"被写界深度::ぼけ(px)", 0.0, 0.0, 200.0, 0.1, L"なし");
auto dof_focus_item = FILTER_ITEM_TRACK(L"被写界深度::ピントの位置(px)", 0.0, -5000.0, 5000.0, 0.1);
auto dof_range_item = FILTER_ITEM_TRACK(L"被写界深度::ピントの範囲(px)", 20.0, 0.0, 5000.0, 0.1);
auto dof_falloff_item = FILTER_ITEM_TRACK(L"被写界深度::ぼけきる距離(px)", 200.0, 0.0, 5000.0, 0.1);

// 質感プリセット: 質感・ライティング・演出の設定をファイルに保存し、別のオブジェクトで読み込む
void save_preset_clicked(EDIT_SECTION* edit, OBJECT_HANDLE object, LPCWSTR effect, LPCWSTR item);
void load_preset_clicked(EDIT_SECTION* edit, OBJECT_HANDLE object, LPCWSTR effect, LPCWSTR item);
auto group_preset = FILTER_ITEM_GROUP(L"質感プリセット", false);
auto preset_with_shape_item = FILTER_ITEM_CHECK(L"プリセット::形と縁取りの太さも", false);
auto preset_save_item = FILTER_ITEM_BUTTON(L"プリセットを保存", save_preset_clicked);
auto preset_load_item = FILTER_ITEM_BUTTON(L"プリセットを読み込む", load_preset_clicked);
auto glow_color_hide = FILTER_ITEM_HIDE_RULE(L"発光::色", L"発光::色の取り方", FILTER_ITEM_HIDE_RULE::OPERATOR::EQUAL,
                                             static_cast<int>(TextGlowColor::Surface));

// 文字アニメ (文字ごとの登場・退場)。OFF のときは中の項目を隠す
FILTER_ITEM_SELECT::ITEM anim_unit_list[] = {
    {L"文字", static_cast<int>(AnimUnit::Characters)},
    {L"文字 (空白を除く)", static_cast<int>(AnimUnit::CharactersExcludingSpaces)},
    {L"単語", static_cast<int>(AnimUnit::Words)},
    {L"行", static_cast<int>(AnimUnit::Lines)},
    {L"全体", static_cast<int>(AnimUnit::Whole)},
    {nullptr, 0},
};
FILTER_ITEM_SELECT::ITEM anim_order_list[] = {
    {L"先頭から", static_cast<int>(AnimOrder::Forward)},  {L"末尾から", static_cast<int>(AnimOrder::Reverse)},
    {L"ランダム", static_cast<int>(AnimOrder::Random)},    {L"中央から", static_cast<int>(AnimOrder::CenterOut)},
    {L"外側から", static_cast<int>(AnimOrder::OutsideIn)}, {nullptr, 0},
};
FILTER_ITEM_SELECT::ITEM anim_easing_list[] = {
    {L"時間制御", static_cast<int>(Easing::Custom)},     {L"直線", static_cast<int>(Easing::Linear)},        {L"加速", static_cast<int>(Easing::EaseIn)},
    {L"減速", static_cast<int>(Easing::EaseOut)},       {L"加速→減速", static_cast<int>(Easing::EaseInOut)},
    {L"行き過ぎて戻る", static_cast<int>(Easing::BackOut)}, {L"ばね", static_cast<int>(Easing::ElasticOut)},
    {L"バウンド", static_cast<int>(Easing::BounceOut)},  {nullptr, 0},
};
constexpr wchar_t kItemAnimEnable[] = L"文字アニメを使う";
auto group_anim = FILTER_ITEM_GROUP(L"文字アニメ", false);
auto anim_enable_item = FILTER_ITEM_CHECK(kItemAnimEnable, false);
// 時間: 正なら登場 (始まりから)、負なら退場 (終わりに向かって)、0 なら動かさない (FlowType と同じ考え方)。
// 中間点で区間ごとに正・負を変えれば、1 つのオブジェクトで登場と退場ができる
constexpr wchar_t kItemAnimCurve[] = L"文字アニメ::時間制御";
auto anim_duration_item = FILTER_ITEM_TRACK(L"文字アニメ::時間(秒)", 1.0, -100.0, 100.0, 0.01, L"なし");
auto anim_start_item = FILTER_ITEM_TRACK(L"文字アニメ::タイミング(秒)", 0.0, -100.0, 100.0, 0.01);
auto anim_unit_item = FILTER_ITEM_SELECT(L"文字アニメ::単位", static_cast<int>(AnimUnit::CharactersExcludingSpaces), anim_unit_list);
auto anim_order_item = FILTER_ITEM_SELECT(L"文字アニメ::順番", static_cast<int>(AnimOrder::Forward), anim_order_list);
auto anim_overlap_item = FILTER_ITEM_TRACK(L"文字アニメ::重なり(%)", 60.0, 0.0, 100.0, 0.1);
auto anim_easing_item = FILTER_ITEM_SELECT(L"文字アニメ::カーブ", static_cast<int>(Easing::Custom), anim_easing_list);
// カーブが「時間制御」のとき、このトラックバーに付けた移動 (0 → 1) の形がカーブになる。移動なしなら直線
auto anim_curve_item = FILTER_ITEM_TRACK(kItemAnimCurve, 0.0, 0.0, 1.0, 0.001);
auto anim_seed_item = FILTER_ITEM_TRACK(L"文字アニメ::乱数", 1.0, 1.0, 10000.0, 1.0);
auto anim_x_item = FILTER_ITEM_TRACK(L"文字アニメ::X", 0.0, -10000.0, 10000.0, 0.1);
auto anim_y_item = FILTER_ITEM_TRACK(L"文字アニメ::Y", 0.0, -10000.0, 10000.0, 0.1);
auto anim_z_item = FILTER_ITEM_TRACK(L"文字アニメ::Z", -300.0, -10000.0, 10000.0, 0.1);
auto anim_rx_item = FILTER_ITEM_TRACK(L"文字アニメ::X軸回転", 0.0, -3600.0, 3600.0, 0.01);
auto anim_ry_item = FILTER_ITEM_TRACK(L"文字アニメ::Y軸回転", 90.0, -3600.0, 3600.0, 0.01);
auto anim_rz_item = FILTER_ITEM_TRACK(L"文字アニメ::Z軸回転", 0.0, -3600.0, 3600.0, 0.01);
auto anim_scale_item = FILTER_ITEM_TRACK(L"文字アニメ::拡大率(%)", 0.0, 0.0, 1000.0, 0.1);
auto anim_opacity_item = FILTER_ITEM_TRACK(L"文字アニメ::不透明度(%)", 100.0, 0.0, 100.0, 0.1);
// 回転・拡大の中心を、文字の中心からずらす量 (px)
auto anim_pivot_x_item = FILTER_ITEM_TRACK(L"文字アニメ::中心X", 0.0, -10000.0, 10000.0, 0.1);
auto anim_pivot_y_item = FILTER_ITEM_TRACK(L"文字アニメ::中心Y", 0.0, -10000.0, 10000.0, 0.1);
auto anim_pivot_z_item = FILTER_ITEM_TRACK(L"文字アニメ::中心Z", 0.0, -10000.0, 10000.0, 0.1);
#define TEXT3D_ANIM_HIDE(NAME) FILTER_ITEM_HIDE_RULE(NAME, kItemAnimEnable, FILTER_ITEM_HIDE_RULE::OPERATOR::EQUAL, 0)
FILTER_ITEM_HIDE_RULE anim_hide_rules[] = {
    TEXT3D_ANIM_HIDE(kItemAnimCurve),            TEXT3D_ANIM_HIDE(L"文字アニメ::タイミング(秒)"),
    TEXT3D_ANIM_HIDE(L"文字アニメ::時間(秒)"),   TEXT3D_ANIM_HIDE(L"文字アニメ::単位"),
    TEXT3D_ANIM_HIDE(L"文字アニメ::順番"),       TEXT3D_ANIM_HIDE(L"文字アニメ::重なり(%)"),
    TEXT3D_ANIM_HIDE(L"文字アニメ::カーブ"),     TEXT3D_ANIM_HIDE(L"文字アニメ::乱数"),
    TEXT3D_ANIM_HIDE(L"文字アニメ::X"),          TEXT3D_ANIM_HIDE(L"文字アニメ::Y"),
    TEXT3D_ANIM_HIDE(L"文字アニメ::Z"),          TEXT3D_ANIM_HIDE(L"文字アニメ::X軸回転"),
    TEXT3D_ANIM_HIDE(L"文字アニメ::Y軸回転"),    TEXT3D_ANIM_HIDE(L"文字アニメ::Z軸回転"),
    TEXT3D_ANIM_HIDE(L"文字アニメ::拡大率(%)"),   TEXT3D_ANIM_HIDE(L"文字アニメ::不透明度(%)"),
    TEXT3D_ANIM_HIDE(L"文字アニメ::中心X"),       TEXT3D_ANIM_HIDE(L"文字アニメ::中心Y"),
    TEXT3D_ANIM_HIDE(L"文字アニメ::中心Z"),
};
#undef TEXT3D_ANIM_HIDE
static_assert(std::size(anim_hide_rules) == 19, "items[] の anim_hide_rules の並びと合わせる");

auto group_rotation = FILTER_ITEM_GROUP(L"文字の向き");
auto rx_item = FILTER_ITEM_TRACK(kItemRotX, 0.0, -3600.0, 3600.0, 0.01);
auto ry_item = FILTER_ITEM_TRACK(kItemRotY, 0.0, -3600.0, 3600.0, 0.01);
auto rz_item = FILTER_ITEM_TRACK(L"Z軸回転", 0.0, -3600.0, 3600.0, 0.01);

auto group_output = FILTER_ITEM_GROUP(L"出力", false);
auto out_width_item = FILTER_ITEM_TRACK(L"出力の幅", 0.0, 0.0, 8192.0, 1.0, L"シーン");
auto out_height_item = FILTER_ITEM_TRACK(L"出力の高さ", 0.0, 0.0, 8192.0, 1.0, L"シーン");
auto msaa_item = FILTER_ITEM_SELECT(L"アンチエイリアス", 4, msaa_list);
auto ssaa_item = FILTER_ITEM_SELECT(L"高品質の縮小", 1, ssaa_list);
auto culling_item = FILTER_ITEM_CHECK(L"裏面を描かない", true);
auto log_item = FILTER_ITEM_CHECK(L"ログ出力", false);
// 重さの計測 (S0)。GPU の完了を待って工程ごとに測るので、オンの間は少し重くなる。docs/s0-measure.md
auto measure_item = FILTER_ITEM_CHECK(L"重さの計測", false);
auto group_end = FILTER_ITEM_GROUP(L"");

FILTER_ITEM_DATA<ViewData> view_item = {kItemView};

void* items[] = {
    &text_item, &font_item, &size_item, &letter_spacing_item, &line_spacing_item, &align_item,
    &group_shape, &depth_item, &bevel_profile_item, &bevel_sides_item, &bevel_width_item, &bevel_depth_item,
    &bevel_segments_item, &bevel_quality_item,
    &group_material, &face_material_item, &side_material_item, &roughness_item,
    &gradient_enable_item, &gradient_colors_item, &gradient_blend_item, &gradient_range_item, &gradient_angle_item,
    &gradient_target_item,
#define TEXT3D_LETTER_LIST(I)                                                                                      \
    &letter_items[I].group, &letter_items[I].select, &letter_items[I].spec, &letter_items[I].face,               \
        &letter_items[I].side, &letter_items[I].color, &letter_items[I].gradient
    TEXT3D_LETTER_LIST(0), TEXT3D_LETTER_LIST(1), TEXT3D_LETTER_LIST(2),
#undef TEXT3D_LETTER_LIST
    &group_border, &border_count_item, &border_join_item,
    &border_items[0].group, &border_items[0].width, &border_items[0].step_back, &border_items[0].thickness,
    &border_items[0].bevel, &border_items[0].bevel_profile, &border_items[0].material, &border_items[0].color, &border_items[0].glow,
    &border_items[0].gradient, &border_items[0].gradient_colors, &border_items[0].gradient_blend,
    &border_items[0].gradient_angle, &border_items[0].gradient_target,
    &border_items[1].group, &border_items[1].width, &border_items[1].step_back, &border_items[1].thickness,
    &border_items[1].bevel, &border_items[1].bevel_profile, &border_items[1].material, &border_items[1].color, &border_items[1].glow,
    &border_items[1].gradient, &border_items[1].gradient_colors, &border_items[1].gradient_blend,
    &border_items[1].gradient_angle, &border_items[1].gradient_target,
    &border_items[2].group, &border_items[2].width, &border_items[2].step_back, &border_items[2].thickness,
    &border_items[2].bevel, &border_items[2].bevel_profile, &border_items[2].material, &border_items[2].color, &border_items[2].glow,
    &border_items[2].gradient, &border_items[2].gradient_colors, &border_items[2].gradient_blend,
    &border_items[2].gradient_angle, &border_items[2].gradient_target,
    &border_items[3].group, &border_items[3].width, &border_items[3].step_back, &border_items[3].thickness,
    &border_items[3].bevel, &border_items[3].bevel_profile, &border_items[3].material, &border_items[3].color, &border_items[3].glow,
    &border_items[3].gradient, &border_items[3].gradient_colors, &border_items[3].gradient_blend,
    &border_items[3].gradient_angle, &border_items[3].gradient_target,
    &group_light, &exposure_item, &env_kind_item, &env_file_item, &env_intensity_item, &env_rotation_item, &key_light_item,
    &group_bloom, &bloom_intensity_item, &bloom_threshold_item, &bloom_scatter_item,
    &group_glint, &glint_intensity_item, &glint_threshold_item, &glint_rays_item, &glint_angle_item, &glint_length_item,
    &glint_spacing_item,
    &group_shine, &shine_strength_item, &shine_position_item, &shine_duration_item, &shine_delay_item, &shine_interval_item,
    &shine_angle_item, &shine_width_item, &shine_softness_item, &shine_color_item, &shine_target_item,
    &pattern_items[0].group, &pattern_items[0].type, &pattern_items[0].target, &pattern_items[0].strength,
    &pattern_items[0].scale, &pattern_items[0].angle, &pattern_items[0].color,
    &pattern_items[1].group, &pattern_items[1].type, &pattern_items[1].target, &pattern_items[1].strength,
    &pattern_items[1].scale, &pattern_items[1].angle, &pattern_items[1].color,
    &group_iridescence, &iri_strength_item, &iri_thickness_item, &iri_variation_item, &iri_scale_item, &iri_target_item,
    &group_text_glow, &glow_strength_item, &glow_mode_item, &glow_color_item, &glow_target_item, &glow_pulse_speed_item,
    &glow_pulse_depth_item,
    &group_ao, &ao_strength_item, &ao_radius_item,
    &group_groove, &groove_count_item, &groove_width_item, &groove_depth_item, &groove_dark_item, &groove_target_item,
    &group_dof, &dof_blur_item, &dof_focus_item, &dof_range_item, &dof_falloff_item,
    &group_shadow, &shadow_opacity_item, &shadow_color_item, &shadow_distance_item, &shadow_angle_item, &shadow_blur_item,
    &group_preset, &preset_with_shape_item, &preset_save_item, &preset_load_item,
    &group_anim, &anim_enable_item, &anim_duration_item, &anim_start_item, &anim_unit_item,
    &anim_order_item, &anim_overlap_item, &anim_easing_item, &anim_curve_item, &anim_seed_item, &anim_x_item, &anim_y_item, &anim_z_item,
    &anim_rx_item, &anim_ry_item, &anim_rz_item, &anim_scale_item, &anim_opacity_item,
    &anim_pivot_x_item, &anim_pivot_y_item, &anim_pivot_z_item,
    &group_rotation, &rx_item, &ry_item, &rz_item,
    &group_output, &out_width_item, &out_height_item, &msaa_item, &ssaa_item, &culling_item, &log_item, &measure_item,
    &group_end, &view_item,
    // 非表示の条件は最後に置く (SDK の CHANGELOG: 以前は HIDE_RULE より後の項目の値が反映されない不具合があった)
#define TEXT3D_BORDER_HIDE(I)                                                                                      \
    &border_items[I].hide, &border_items[I].hide_items[0], &border_items[I].hide_items[1], &border_items[I].hide_items[2], \
        &border_items[I].hide_items[3], &border_items[I].hide_items[4], &border_items[I].hide_items[5],              \
        &border_items[I].hide_items[6], &border_items[I].hide_items[7], &border_items[I].hide_items[8],               \
        &border_items[I].hide_items[9], &border_items[I].hide_items[10], &border_items[I].hide_items[11],            \
        &border_items[I].hide_items[12], &border_items[I].gradient_hide[0], &border_items[I].gradient_hide[1],       \
        &border_items[I].gradient_hide[2], &border_items[I].gradient_hide[3]
    TEXT3D_BORDER_HIDE(0), TEXT3D_BORDER_HIDE(1), TEXT3D_BORDER_HIDE(2), TEXT3D_BORDER_HIDE(3),
#undef TEXT3D_BORDER_HIDE
    &anim_hide_rules[0], &anim_hide_rules[1], &anim_hide_rules[2], &anim_hide_rules[3], &anim_hide_rules[4],
    &anim_hide_rules[5], &anim_hide_rules[6], &anim_hide_rules[7], &anim_hide_rules[8], &anim_hide_rules[9],
    &anim_hide_rules[10], &anim_hide_rules[11], &anim_hide_rules[12], &anim_hide_rules[13], &anim_hide_rules[14],
    &anim_hide_rules[15], &anim_hide_rules[16], &anim_hide_rules[17], &anim_hide_rules[18],
    &env_file_hide, &glow_color_hide,
    &gradient_hide_rules[0], &gradient_hide_rules[1], &gradient_hide_rules[2], &gradient_hide_rules[3], &gradient_hide_rules[4],
#define TEXT3D_LETTER_HIDE(I)                                                                                      \
    &letter_items[I].hide_items[0], &letter_items[I].hide_items[1], &letter_items[I].hide_items[2],              \
        &letter_items[I].hide_items[3], &letter_items[I].hide_items[4]
    TEXT3D_LETTER_HIDE(0), TEXT3D_LETTER_HIDE(1), TEXT3D_LETTER_HIDE(2),
#undef TEXT3D_LETTER_HIDE
    &pattern_items[0].hide_items[0], &pattern_items[0].hide_items[1], &pattern_items[0].hide_items[2],
    &pattern_items[0].hide_items[3], &pattern_items[0].hide_items[4],
    &pattern_items[1].hide_items[0], &pattern_items[1].hide_items[1], &pattern_items[1].hide_items[2],
    &pattern_items[1].hide_items[3], &pattern_items[1].hide_items[4],
    nullptr,
};

std::mutex g_render_mutex;
win::Renderer g_filter_renderer;  // 本体のデバイスで描く (オブジェクトの画像)

//---------------------------------------------------------------------
//	重さの計測 (S0)
//---------------------------------------------------------------------
// 「重さの計測」をオンにしたオブジェクトの処理を工程ごとにため、1 秒ごとに「ログ出力」へ 1 行にまとめる。
// エディタの描画 (別のデバイス) も同じ 1 秒にまとめて、二重描画の重さを比べられるようにする
std::atomic<bool> g_measure_on{false};  // 最後に描いたオブジェクトの「重さの計測」(エディタ側が見る)

double now_ms() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

struct Measure {
    std::mutex mutex;
    PerfWindow window{1.0};
    PerfStat call;      // func_proc_video 全体 (GPU の完了待ちを除く)
    PerfStat gap;       // 前の呼び出しの終わりから今回の始まりまで (本体側の時間)
    PerfStat items;     // 項目の値を読んで描画の設定を作る
    PerfStat mesh;      // 文字の形の作り直し (作り直したときだけ)
    PerfStat anim;      // 文字アニメの頂点
    PerfStat render;    // 描画の命令を出す (CPU)
    PerfStat gpu;       // GPU 全体 (タイムスタンプ)
    PerfStat gpu_wall;  // GPU を空にしてから描き終わるまで (CPU の時計。タイムスタンプが使えない環境でも測れる)
    std::wstring gpu_fail;  // タイムスタンプで測れなかった最後の理由
    int gpu_fail_count = 0;
    std::array<PerfStat, win::kGpuStageCount> stages;
    PerfStat editor_cpu, editor_gpu;  // エディタの 1 回の描画
    double last_end_ms = -1.0;
    std::wstring setup;  // 最後の解像度・品質
};
Measure g_measure;

const wchar_t* edit_state_name() {
    const int st = g_edit && g_edit->get_edit_state ? g_edit->get_edit_state() : -1;
    return st == EDIT_HANDLE::EDIT_STATE_EDIT   ? L"編集中"
           : st == EDIT_HANDLE::EDIT_STATE_PLAY ? L"再生中"
           : st == EDIT_HANDLE::EDIT_STATE_SAVE ? L"出力中"
                                                : L"不明";
}

std::wstring stat_text(const wchar_t* name, const PerfStat& s) {
    if (s.count == 0) return format(L" %ls -", name);
    return format(L" %ls %.2f/%.2f", name, s.average(), s.max);
}

// 1 秒たっていたらまとめをログに出して次の区切りを始める (g_measure.mutex の内側で呼ぶ)
void flush_measure_locked(double now) {
    Measure& m = g_measure;
    if (!m.window.tick(now / 1000.0)) return;
    if (m.call.count > 0 || m.editor_cpu.count > 0) {
        const bool editor_shown = g_window && IsWindowVisible(g_window);
        std::wstring line = format(L"[text3d_b] 計測 %ls %d回/秒 平均/最大(ms):", edit_state_name(), m.call.count);
        line += stat_text(L"全体", m.call);
        line += stat_text(L"本体側", m.gap);
        line += stat_text(L"項目", m.items);
        line += stat_text(L"形", m.mesh);
        line += format(L"(%d回)", m.mesh.count);
        line += stat_text(L"文字アニメ", m.anim);
        line += stat_text(L"描画CPU", m.render);
        line += stat_text(L"GPU", m.gpu);
        line += stat_text(L"GPU待ち", m.gpu_wall);
        if (m.gpu_fail_count > 0) line += format(L" (工程別は測れず: %ls %d回)", m.gpu_fail.c_str(), m.gpu_fail_count);
        line += L" [";
        for (int i = 0; i < win::kGpuStageCount; ++i) {
            const PerfStat& st = m.stages[static_cast<std::size_t>(i)];
            line += format(i == 0 ? L"%ls %.2f" : L" %ls %.2f", win::kGpuStageNames[i], st.average());
        }
        line += L"] ";
        line += m.setup;
        line += format(L" エディタ:%ls %d回", editor_shown ? L"表示" : L"非表示", m.editor_cpu.count);
        if (m.editor_cpu.count > 0) {
            line += stat_text(L"CPU", m.editor_cpu);
            line += stat_text(L"GPU", m.editor_gpu);
        }
        log_info(line);
    }
    m.call.reset();
    m.gap.reset();
    m.items.reset();
    m.mesh.reset();
    m.anim.reset();
    m.render.reset();
    m.gpu.reset();
    m.gpu_wall.reset();
    m.gpu_fail.clear();
    m.gpu_fail_count = 0;
    for (PerfStat& st : m.stages) st.reset();
    m.editor_cpu.reset();
    m.editor_gpu.reset();
}

// 1 回の func_proc_video の計測値
struct FrameMeasure {
    double start = 0.0;
    double items = 0.0;
    double mesh = -1.0;
    double anim = 0.0;
    double wait = 0.0;  // GPU の完了待ち (全体から除く)
};

void add_frame_measure(const FrameMeasure& f, const win::RenderReport& report, int w, int h, const std::wstring& gpu_name) {
    const double end = now_ms();
    const std::lock_guard lock(g_measure.mutex);
    Measure& m = g_measure;
    // 本体側の時間: 前の呼び出しの終わりから今回の始まりまで。1 秒より空いたら操作していなかったとみなして数えない
    if (m.last_end_ms >= 0.0 && f.start - m.last_end_ms <= 1000.0) m.gap.add(f.start - m.last_end_ms);
    m.last_end_ms = end;
    m.call.add(end - f.start - f.wait);
    m.items.add(f.items);
    m.mesh.add(f.mesh);
    m.anim.add(f.anim);
    m.render.add(report.cpu_ms);
    m.gpu.add(report.gpu_ms);
    m.gpu_wall.add(report.gpu_wall_ms);
    if (report.gpu_fail && report.gpu_fail[0]) {
        m.gpu_fail = report.gpu_fail;
        ++m.gpu_fail_count;
    }
    for (std::size_t i = 0; i < m.stages.size(); ++i) m.stages[i].add(report.gpu_stage_ms[i]);
    m.setup = format(L"%dx%d msaa=%d ssaa=%d 三角形=%zu GPU名=%ls", w, h, report.msaa_used, report.ssaa_used, report.triangles,
                     gpu_name.c_str());
    flush_measure_locked(end);
}

void add_editor_measure(double cpu_ms, double gpu_ms) {
    const std::lock_guard lock(g_measure.mutex);
    g_measure.editor_cpu.add(cpu_ms);
    g_measure.editor_gpu.add(gpu_ms);
    flush_measure_locked(now_ms());
}

struct Instance {
    std::mutex mutex;
    std::wstring text_key;
    std::shared_ptr<const MeshSource> source = std::make_shared<MeshSource>();
    std::uint64_t version = 0;
    // 文字の形・ベベル・縁取りの作り置き。項目を動かしたとき、変わった部分だけ作り直す
    TextMeshCache mesh_cache;
    AnimCache anim_cache;
    OBJECT_HANDLE handle = nullptr;
    std::wstring last_log;
    std::wstring last_env_log;  // 環境の画像についての最後の警告 (同じ内容は繰り返さない)
};

// 「環境の種類」から映り込みの環境を決める。画像が読めなければスタジオ (null) にして警告を出す
std::shared_ptr<const EnvMips> resolve_environment(Instance* inst) {
    const int kind = std::clamp(env_kind_item.value, 0, kEnvKindFile);
    if (kind != kEnvKindFile) {
        // 用意してある環境は終了まで消えないので、持ち主のない shared_ptr で指す
        return std::shared_ptr<const EnvMips>(std::shared_ptr<const EnvMips>{},
                                              &win::preset_environment(static_cast<EnvPreset>(kind)));
    }
    const std::wstring path = env_file_item.value ? env_file_item.value : L"";
    if (path.empty()) return nullptr;
    const win::EnvFileResult er = win::load_environment_file(path);
    std::wstring line;
    if (!er.env) {
        line = L"[text3d_b] 環境の画像を読めません (" + er.error + L")。スタジオで描きます: " + path;
    } else if (er.load_ms >= 0.0 && log_item.value) {
        line = format(L"[text3d_b] 環境の画像を読みました %ls time=%.1fms: ", er.high_dynamic_range ? L"HDR" : L"8bit",
                      er.load_ms) +
               path;
    }
    if (!line.empty() && line != inst->last_env_log) {
        inst->last_env_log = line;
        if (er.env) {
            log_info(line);
        } else {
            log_warn(line);
        }
    }
    return er.env;
}

// ---- 質感プリセット ----

// プリセットに入れる項目の名前。with_shape なら文字のベベル・縁取りの数と太さなどの形も
std::vector<LPCWSTR> preset_item_names(bool with_shape) {
    std::vector<LPCWSTR> n;
    if (with_shape) {
        for (LPCWSTR x : {depth_item.name, bevel_profile_item.name, bevel_sides_item.name, bevel_width_item.name,
                          bevel_depth_item.name, bevel_segments_item.name, bevel_quality_item.name, border_count_item.name,
                          border_join_item.name}) {
            n.push_back(x);
        }
    }
    for (LPCWSTR x : {face_material_item.name, side_material_item.name, roughness_item.name, gradient_enable_item.name,
                      gradient_colors_item.name, gradient_blend_item.name, gradient_range_item.name, gradient_angle_item.name,
                      gradient_target_item.name}) {
        n.push_back(x);
    }
    for (const LetterMaterialItems& l : letter_items) {
        for (LPCWSTR x : {l.select.name, l.spec.name, l.face.name, l.side.name, l.color.name, l.gradient.name}) n.push_back(x);
    }
    for (const BorderItems& b : border_items) {
        if (with_shape) {
            for (LPCWSTR x : {b.width.name, b.step_back.name, b.thickness.name, b.bevel.name, b.bevel_profile.name}) n.push_back(x);
        }
        for (LPCWSTR x : {b.material.name, b.color.name, b.glow.name, b.gradient.name, b.gradient_colors.name,
                          b.gradient_blend.name, b.gradient_angle.name, b.gradient_target.name}) {
            n.push_back(x);
        }
    }
    for (LPCWSTR x : {exposure_item.name, env_kind_item.name, env_file_item.name, env_intensity_item.name, env_rotation_item.name,
                      key_light_item.name, bloom_intensity_item.name, bloom_threshold_item.name, bloom_scatter_item.name,
                      glint_intensity_item.name, glint_threshold_item.name, glint_rays_item.name, glint_angle_item.name,
                      glint_length_item.name, glint_spacing_item.name, shine_strength_item.name, shine_position_item.name,
                      shine_duration_item.name, shine_delay_item.name, shine_interval_item.name, shine_angle_item.name,
                      shine_width_item.name, shine_softness_item.name, shine_color_item.name, shine_target_item.name,
                      iri_strength_item.name, iri_thickness_item.name, iri_variation_item.name, iri_scale_item.name,
                      iri_target_item.name, glow_strength_item.name, glow_mode_item.name, glow_color_item.name,
                      glow_target_item.name, glow_pulse_speed_item.name, glow_pulse_depth_item.name,
                      shadow_opacity_item.name, shadow_color_item.name, shadow_distance_item.name, shadow_angle_item.name,
                      shadow_blur_item.name, ao_strength_item.name, ao_radius_item.name, dof_blur_item.name,
                      dof_focus_item.name, dof_range_item.name, dof_falloff_item.name, groove_count_item.name,
                      groove_width_item.name, groove_depth_item.name, groove_dark_item.name, groove_target_item.name}) {
        n.push_back(x);
    }
    for (const PatternItems& p : pattern_items) {
        for (LPCWSTR x : {p.type.name, p.target.name, p.strength.name, p.scale.name, p.angle.name, p.color.name}) n.push_back(x);
    }
    return n;
}

void save_preset_clicked(EDIT_SECTION* edit, OBJECT_HANDLE object, LPCWSTR effect, LPCWSTR) {
    try {
        if (!edit || !object || !edit->get_object_item_value) return;
        PresetFile preset;
        const bool with_shape = preset_with_shape_item.value;
        preset.kind = with_shape ? "material+shape" : "material";
        int missing = 0;
        for (LPCWSTR name : preset_item_names(with_shape)) {
            const LPCSTR v = edit->get_object_item_value(object, effect, name);  // 次の呼び出しまで有効なので、すぐ写す
            if (v) {
                preset.entries.push_back({win::to_utf8(name), v});
            } else {
                ++missing;
            }
        }
        std::wstring path;
        if (!win::choose_preset_to_save(GetActiveWindow(), path)) return;
        if (!win::write_file_bytes(path, write_preset_file(preset))) {
            log_warn(L"[text3d_b] プリセットを保存できません: " + path);
            return;
        }
        log_info(format(L"[text3d_b] プリセットを保存しました (%zu 項目、読めなかった項目 %d): ", preset.entries.size(), missing) + path);
    } catch (...) {
        log_warn(L"[text3d_b] プリセットの保存で例外が発生しました");
    }
}

void load_preset_clicked(EDIT_SECTION* edit, OBJECT_HANDLE object, LPCWSTR effect, LPCWSTR) {
    try {
        if (!edit || !object || !edit->set_object_item_value) return;
        std::wstring path;
        if (!win::choose_preset_to_open(GetActiveWindow(), path)) return;
        std::string bytes;
        PresetFile preset;
        std::string err;
        if (!win::read_file_bytes(path, bytes)) {
            log_warn(L"[text3d_b] プリセットを読めません: " + path);
            return;
        }
        if (!parse_preset_file(bytes, preset, &err)) {
            log_warn(L"[text3d_b] プリセットを読めません (" + win::from_utf8(err) + L"): " + path);
            return;
        }
        // 質感・形の項目だけを入れる (文字列・フォント・文字アニメなどは、ファイルに書いてあっても変えない)
        const std::vector<LPCWSTR> allowed = preset_item_names(true);
        int applied = 0, skipped = 0, failed = 0;
        for (const PresetEntry& e : preset.entries) {
            const std::wstring key = win::from_utf8(e.key);
            const bool ok_key = std::any_of(allowed.begin(), allowed.end(), [&](LPCWSTR a) { return key == a; });
            if (!ok_key) {
                ++skipped;
            } else if (edit->set_object_item_value(object, effect, key.c_str(), e.value.c_str())) {
                ++applied;
            } else {
                ++failed;
            }
        }
        log_info(format(L"[text3d_b] プリセットを読み込みました (入れた %d、対象外 %d、入れられなかった %d): ", applied, skipped, failed) +
                 path);
    } catch (...) {
        log_warn(L"[text3d_b] プリセットの読み込みで例外が発生しました");
    }
}

void* func_create(int64_t) {
    try {
        return new Instance();
    } catch (...) {
        return nullptr;
    }
}

void func_destroy(int64_t, void* userdata) {
    auto* inst = static_cast<Instance*>(userdata);
    if (!inst) return;
    {
        const std::lock_guard lock(g_registry_mutex);
        if (inst->handle) g_registry.erase(inst->handle);
    }
    {
        const std::lock_guard lock(g_render_mutex);
        g_filter_renderer.forget(inst);
    }
    delete inst;
}

int border_count() { return std::clamp(border_count_item.value, 0, kMaxBorderLayers); }

MeshMaterials materials_from_items() {
    MeshMaterials m;
    m.text.front = win::material_from_item(face_material_item.value, roughness_item.value);
    m.text.bevel = m.text.front;
    m.text.side = win::material_from_item(side_material_item.value, roughness_item.value);
    m.text.back = m.text.side;
    for (int i = 0; i < kMaxBorderLayers; ++i) {
        const BorderItems& b = border_items[i];
        const Vec3 color = win::color_item_to_linear(b.color);
        PbrMaterial mat = tinted(win::material_from_item(b.material.value, roughness_item.value), color);
        mat.emission = color * static_cast<float>(std::max(0.0, b.glow.value) / 100.0);
        m.borders[static_cast<size_t>(i)] = uniform_face_materials(mat);
    }
    return m;
}

// 文字ごとの質感 (どの文字かは描くときに文字列から letter_material_ids で決める)
LetterMaterials letter_materials_from_items() {
    LetterMaterials out{};
    for (int k = 0; k < kMaxLetterMaterials; ++k) {
        const LetterMaterialItems& l = letter_items[k];
        LetterMaterial& lm = out[static_cast<std::size_t>(k)];
        lm.select = static_cast<LetterSelect>(std::clamp(l.select.value, 0, 2));
        const std::wstring spec = l.spec.value ? l.spec.value : L"";
        lm.spec = utf16_to_utf32(std::u16string(spec.begin(), spec.end()));
        const Vec3 color = win::color_item_to_linear(l.color);
        const PbrMaterial face = tinted(win::material_from_item(l.face.value, roughness_item.value), color);
        const PbrMaterial side = tinted(win::material_from_item(l.side.value, roughness_item.value), color);
        lm.materials = {face, face, side, side};
        lm.gradient = l.gradient.value;
    }
    return out;
}

// 「ベベルの形」の値 → 形 (知らない値は丸み)
BevelProfile bevel_profile_of(int value) {
    return value >= 0 && value < kBevelProfileCount ? static_cast<BevelProfile>(value) : BevelProfile::Round;
}

// 色の一覧の項目 → グラデーションの色
void gradient_stops_from_item(const FILTER_ITEM_COLOR_LIST<kMaxGradientStops>& item, ColorGradient& g) {
    g.count = std::clamp(item.num, 0, kMaxGradientStops);
    for (int i = 0; i < g.count; ++i) {
        const auto& v = item.value[i];
        GradientStop& st = g.stops[static_cast<std::size_t>(i)];
        st.color = srgb_to_linear(Vec3{static_cast<float>(v.color.r) / 255.0f, static_cast<float>(v.color.g) / 255.0f,
                                       static_cast<float>(v.color.b) / 255.0f});
        st.position = static_cast<float>(v.position) / 10000.0f;
    }
    sort_gradient_stops(g);
}

GradientBlend gradient_blend_of(int value) {
    return value == static_cast<int>(GradientBlend::Replace) ? GradientBlend::Replace : GradientBlend::Multiply;
}

ColorGradient gradient_from_items() {
    ColorGradient g;
    g.enabled = gradient_enable_item.value;
    gradient_stops_from_item(gradient_colors_item, g);
    g.angle_deg = static_cast<float>(gradient_angle_item.value);
    g.blend = gradient_blend_of(gradient_blend_item.value);
    g.range = gradient_range_item.value == static_cast<int>(GradientRange::PerGlyph) ? GradientRange::PerGlyph
                                                                                      : GradientRange::Whole;
    g.slot_mask = gradient_slot_mask(static_cast<GradientTarget>(
        std::clamp(gradient_target_item.value, 0, static_cast<int>(GradientTarget::Count) - 1)));
    return g;
}

// 縁取りごとのグラデーション ([i] = 縁取り i + 1)。使わない縁取りのものは切っておく
std::array<ColorGradient, kMaxBorderLayers> border_gradients_from_items() {
    std::array<ColorGradient, kMaxBorderLayers> out{};
    for (int i = 0; i < kMaxBorderLayers; ++i) {
        const BorderItems& b = border_items[i];
        ColorGradient& g = out[static_cast<std::size_t>(i)];
        g.enabled = b.gradient.value && i < border_count();
        gradient_stops_from_item(b.gradient_colors, g);
        g.angle_deg = static_cast<float>(b.gradient_angle.value);
        g.blend = gradient_blend_of(b.gradient_blend.value);
        g.slot_mask = border_gradient_slot_mask(
            i + 1, static_cast<GradientTarget>(std::clamp(b.gradient_target.value, 0, kBorderGradientTargetCount - 1)));
    }
    return out;
}

BevelQuality bevel_quality() {
    return static_cast<BevelQuality>(std::clamp(bevel_quality_item.value, 0, static_cast<int>(BevelQuality::Count) - 1));
}

std::vector<BorderLayerParams> borders_from_items() {
    std::vector<BorderLayerParams> out;
    const auto join = static_cast<BorderJoin>(std::clamp(border_join_item.value, 0, 2));
    for (int i = 0; i < border_count(); ++i) {
        const BorderItems& b = border_items[i];
        BorderLayerParams p;
        p.width = static_cast<float>(b.width.value);  // 0 の縁は core が飛ばす (番号は詰めない)
        p.step_back = static_cast<float>(b.step_back.value);
        p.thickness = static_cast<float>(b.thickness.value);
        p.join = join;
        const float bevel = static_cast<float>(b.bevel.value);
        if (bevel > 0.0f) {
            // 縁のベベルの段数は「ベベルの精度」から自動 (階段は 2 段)
            const BevelProfile profile = bevel_profile_of(b.bevel_profile.value);
            const int segments = auto_bevel_segments(profile, bevel, bevel, bevel_quality(), 2);
            p.bevel = {BevelSides::Front, profile, bevel, bevel, segments};
        }
        out.push_back(p);
    }
    return out;
}

ViewData sanitize(ViewData v) {
    if (!std::isfinite(v.yaw)) v.yaw = 0.0f;
    if (!std::isfinite(v.pitch)) v.pitch = 0.0f;
    v.pitch = std::clamp(v.pitch, -89.0f, 89.0f);
    if (!std::isfinite(v.distance) || v.distance < 50.0f) v.distance = 1024.0f;
    return v;
}

// 内蔵カメラ: 原点のまわりを回る。distance の位置で z=0 が等倍になるよう焦点距離 = 距離
struct FrameCamera {
    Mat4 view_proj;
    Vec3 eye;
    float focal_px = 1024.0f;
    float near_z = 1.0f;
    float far_z = 100000.0f;
};

// focal_scale: 描く大きさ / 出力の大きさ (高品質の縮小なら k、エディタならウィンドウの高さ / 出力の高さ)。
// 焦点距離をこの倍率で伸ばすと、どの大きさで描いても出力と同じ写り方になる
FrameCamera make_frame_camera(const ViewData& view, float width, float height, float focal_scale = 1.0f) {
    Camera cam;
    cam.eye = orbit_eye({}, view.yaw, view.pitch, view.distance);
    cam.target = {};
    cam.focal_px = view.distance * focal_scale;
    cam.far_z = view.distance + 20000.0f;
    return {perspective_px(width, height, cam.focal_px, cam.near_z, cam.far_z) * view_matrix(cam), cam.eye, cam.focal_px,
            cam.near_z, cam.far_z};
}

win::FrameParams frame_params(const RenderedObject& r, float width, float height, float focal_scale = 1.0f) {
    const FrameCamera fc = make_frame_camera(r.view, width, height, focal_scale);
    win::FrameParams p;
    p.view_proj = fc.view_proj;
    p.eye = fc.eye;
    p.proj_focal_px = fc.focal_px;
    p.proj_near = fc.near_z;
    p.proj_far = fc.far_z;
    p.ao = r.ao;
    p.dof = r.dof;
    p.side_groove = r.side_groove;
    p.side_z = r.side_z;
    p.dof_focus_z = r.view.distance + r.dof.focus_offset;  // 注視点 (文字の中心) までの距離 + ずらし
    p.materials = r.materials;
    p.letter_materials = r.letter_materials;
    p.letter_ids = r.letter_ids;
    p.exposure = r.exposure;
    p.environment = r.environment.get();
    p.env_intensity = r.env_intensity;
    p.env_rotation_deg = r.env_rotation;
    p.key_light = r.key_light;
    p.bloom = r.bloom;
    p.glint = r.glint;
    p.shine = r.shine;
    p.shine_center = r.shine_center;
    p.patterns = r.patterns;
    p.gradient = r.gradient;
    p.border_gradients = r.border_gradients;
    p.iridescence = r.iridescence;
    p.text_glow = r.text_glow;
    p.shadow = r.shadow;
    if (r.source && r.source->mesh) {
        const Bounds& lb = r.source->mesh->letters_bounds;
        p.gradient_lo = {lb.min.x, lb.min.y};
        p.gradient_hi = {lb.max.x, lb.max.y};
        for (int i = 0; i < kMaxBorderLayers; ++i) {
            const Bounds& bb = r.source->mesh->layer_bounds[static_cast<std::size_t>(i + 1)];
            p.border_gradient_lo[static_cast<std::size_t>(i)] = {bb.min.x, bb.min.y};
            p.border_gradient_hi[static_cast<std::size_t>(i)] = {bb.max.x, bb.max.y};
        }
    }
    p.culling = r.culling;
    p.msaa = 4;
    return p;
}

// 「時間制御」のトラックバーの値を、オブジェクトの長さ全体で 65 点読んでカーブにする。
// get_effect_track_value のフレーム番号がオブジェクト基準かシーン基準かは SDK のコメントからは分からないので、
// 今のフレームの値 (current) と一致する方を使う (一度決まったら覚える)
std::atomic<int> g_track_frame_base{0};  // 0 未確定, 1 オブジェクト基準, 2 シーン基準
std::atomic<bool> g_curve_warned{false};

std::vector<float> sample_custom_curve(FILTER_PROC_VIDEO* video, double current) {
    constexpr int kSamples = 65;
    EDIT_SECTION* edit = video->edit;
    if (!edit || !edit->find_effect || !edit->get_effect_track_value) return {};
    EFFECT_HANDLE effect = edit->find_effect(video->object->handle, kFilterName);
    if (!effect) return {};
    const double rel_now = video->object->frame;
    const double scene_offset = video->object->frame_s;
    int base = g_track_frame_base.load();
    if (base == 0) {
        double v_rel = 0.0, v_abs = 0.0;
        const bool ok_rel = edit->get_effect_track_value(effect, kItemAnimCurve, rel_now, &v_rel);
        const bool ok_abs = edit->get_effect_track_value(effect, kItemAnimCurve, rel_now + scene_offset, &v_abs);
        const bool match_rel = ok_rel && std::abs(v_rel - current) < 1e-6;
        const bool match_abs = ok_abs && std::abs(v_abs - current) < 1e-6;
        if (match_rel != match_abs) {
            base = match_rel ? 1 : 2;
            g_track_frame_base.store(base);
            log_info(format(L"[text3d_b] 時間制御: get_effect_track_value のフレームは%ls基準",
                            base == 1 ? L"オブジェクト" : L"シーン"));
        } else if (!ok_rel && !ok_abs) {
            if (!g_curve_warned.exchange(true)) log_warn(L"[text3d_b] 時間制御のトラックバーを読めません (直線で動かします)");
            return {};
        }
    }
    const double start = base == 2 ? scene_offset : 0.0;
    const double last = std::max(video->object->frame_total - 1, 1);
    std::vector<float> samples;
    samples.reserve(kSamples);
    for (int i = 0; i < kSamples; ++i) {
        double v = 0.0;
        if (!edit->get_effect_track_value(effect, kItemAnimCurve, start + last * i / (kSamples - 1), &v)) return {};
        samples.push_back(static_cast<float>(v));
    }
    return normalize_custom_curve(samples);
}

bool func_proc_video(FILTER_PROC_VIDEO* video) {
    try {
        FrameMeasure fm;
        fm.start = now_ms();
        Instance local;
        Instance* inst = video->userdata ? static_cast<Instance*>(video->userdata) : &local;
        const std::lock_guard lock(inst->mutex);
        inst->handle = video->object->handle;

        win::GpuTextParams tp;
        tp.text = text_item.value ? text_item.value : L"";
        tp.font = font_item.value ? font_item.value : L"";
        tp.size = static_cast<float>(size_item.value);
        tp.letter_spacing = static_cast<float>(letter_spacing_item.value);
        tp.line_spacing = static_cast<float>(line_spacing_item.value);
        tp.align = static_cast<Align>(std::clamp(align_item.value, 0, 2));
        tp.depth = static_cast<float>(depth_item.value);
        tp.bevel_profile = bevel_profile_of(bevel_profile_item.value);
        tp.bevel_sides = static_cast<BevelSides>(std::clamp(bevel_sides_item.value, 1, 2));
        tp.bevel_width = static_cast<float>(bevel_width_item.value);
        tp.bevel_depth = static_cast<float>(bevel_depth_item.value);
        tp.bevel_segments = static_cast<int>(std::lround(bevel_segments_item.value));
        if (tp.bevel_segments <= 0) {
            tp.bevel_segments = auto_bevel_segments(tp.bevel_profile, tp.bevel_width, tp.bevel_depth, bevel_quality(), 4);
        }
        tp.curve_tolerance = bevel_quality_curve_tolerance(bevel_quality());
        tp.borders = borders_from_items();
        // 文字アニメで単位が「全体」以外なら、縁取りも文字と一緒に動くよう文字ごとに作る
        const bool animated = anim_enable_item.value;
        const auto anim_unit = static_cast<AnimUnit>(std::clamp(anim_unit_item.value, 0, 4));
        tp.borders_per_glyph = animated && anim_unit != AnimUnit::Whole;
        std::wstring key = tp.key();
        double t_mark = now_ms();
        fm.items += t_mark - fm.start;
        if (key != inst->text_key) {
            inst->text_key = std::move(key);
            win::GpuTextMesh mesh = win::build_gpu_text_mesh(video->edit, g_dwrite.Get(), tp, &inst->mesh_cache);
            fm.mesh = now_ms() - t_mark;
            if (log_item.value) {
                log_info(format(L"[text3d_b] メッシュ作成 triangles=%zu time=%.1fms host_font=%d 作り直し: 文字の形=%d ベベル=%d 縁取り=%d",
                                mesh.vertices.size() / 3, mesh.build_ms, mesh.host_font ? 1 : 0, mesh.rebuilt_shapes,
                                mesh.rebuilt_bevels, mesh.rebuilt_borders));
            }
            auto source = std::make_shared<MeshSource>();
            source->rest = std::move(mesh.vertices);
            source->mesh = std::move(mesh.mesh);
            source->text = std::move(mesh.text);
            inst->source = std::move(source);
            inst->version = ++g_mesh_version;
            t_mark = now_ms();
        }

        RenderedObject r;
        r.source = inst->source;
        r.version = inst->version;
        r.animated = animated && anim_progress_from_time(anim_duration_item.value, anim_start_item.value,
                                                         video->object->time, video->object->time_total,
                                                         r.anim.direction, r.progress);
        if (r.animated) {
            TextAnimParams& a = r.anim;
            a.unit = anim_unit;
            a.order = static_cast<AnimOrder>(std::clamp(anim_order_item.value, 0, 4));
            a.easing = static_cast<Easing>(std::clamp(anim_easing_item.value, 0, 7));
            a.overlap = static_cast<float>(anim_overlap_item.value / 100.0);
            a.seed = static_cast<std::uint32_t>(std::max(1L, std::lround(anim_seed_item.value)));
            a.transform.position = {static_cast<float>(anim_x_item.value), static_cast<float>(anim_y_item.value),
                                    static_cast<float>(anim_z_item.value)};
            a.transform.rotation_deg = {static_cast<float>(anim_rx_item.value), static_cast<float>(anim_ry_item.value),
                                        static_cast<float>(anim_rz_item.value)};
            const float sc = static_cast<float>(anim_scale_item.value / 100.0);
            a.transform.scale = {sc, sc, sc};
            a.transform.opacity = static_cast<float>(anim_opacity_item.value / 100.0);
            a.transform.pivot = {static_cast<float>(anim_pivot_x_item.value), static_cast<float>(anim_pivot_y_item.value),
                                 static_cast<float>(anim_pivot_z_item.value)};
            if (a.easing == Easing::Custom) a.custom_curve = sample_custom_curve(video, anim_curve_item.value);
        }
        r.rx = static_cast<float>(rx_item.value);
        r.ry = static_cast<float>(ry_item.value);
        r.rz = static_cast<float>(rz_item.value);
        r.view = sanitize(view_item.value ? *view_item.value : ViewData{});
        r.materials = materials_from_items();
        r.letter_materials = letter_materials_from_items();
        if (r.source) r.letter_ids = letter_material_ids(r.source->text, r.letter_materials);
        r.gradient = gradient_from_items();
        r.border_gradients = border_gradients_from_items();
        r.exposure = static_cast<float>(exposure_item.value);
        r.environment = resolve_environment(inst);
        r.env_intensity = static_cast<float>(env_intensity_item.value);
        r.env_rotation = static_cast<float>(env_rotation_item.value);
        r.key_light = static_cast<float>(key_light_item.value);
        r.bloom.intensity = static_cast<float>(bloom_intensity_item.value / 100.0);
        r.bloom.threshold = static_cast<float>(bloom_threshold_item.value);
        r.bloom.scatter = static_cast<float>(bloom_scatter_item.value / 100.0);
        r.glint.intensity = static_cast<float>(glint_intensity_item.value / 100.0);
        r.glint.threshold = static_cast<float>(glint_threshold_item.value);
        r.glint.rays = static_cast<int>(std::lround(glint_rays_item.value));
        r.glint.angle_deg = static_cast<float>(glint_angle_item.value);
        r.glint.length = static_cast<float>(glint_length_item.value / 100.0);
        r.glint.spacing = static_cast<float>(glint_spacing_item.value / 100.0);
        r.shine.strength = static_cast<float>(shine_strength_item.value / 100.0);
        if (r.shine.strength > 0.0f) {
            r.shine.position = shine_duration_item.value > 0.0
                                   ? shine_auto_position(video->object->time, shine_delay_item.value, shine_interval_item.value,
                                                         shine_duration_item.value)
                                   : static_cast<float>(shine_position_item.value / 100.0);
            r.shine.angle_deg = static_cast<float>(shine_angle_item.value);
            r.shine.width = static_cast<float>(shine_width_item.value);
            r.shine.softness = static_cast<float>(shine_softness_item.value / 100.0);
            r.shine.color = win::color_item_to_linear(shine_color_item);
            r.shine.slot_mask = shine_slot_mask(static_cast<ShineTarget>(std::clamp(shine_target_item.value, 0, 2)));
            if (r.source && r.source->mesh) r.shine_center = shine_center(r.source->mesh->bounds, r.shine);
        }
        for (int k = 0; k < kMaxSurfacePatterns; ++k) {
            const PatternItems& it = pattern_items[k];
            SurfacePattern& pat = r.patterns[static_cast<std::size_t>(k)];
            pat.type = static_cast<PatternType>(std::clamp(it.type.value, 0, kPatternTypeCount - 1));
            pat.slot_mask = pattern_slot_mask(static_cast<PatternTarget>(
                std::clamp(it.target.value, 0, static_cast<int>(PatternTarget::Count) - 1)));
            pat.strength = static_cast<float>(it.strength.value / 100.0);
            pat.scale = static_cast<float>(it.scale.value);
            pat.angle_deg = static_cast<float>(it.angle.value);
            pat.color = win::color_item_to_linear(it.color);
        }
        r.iridescence.strength = static_cast<float>(iri_strength_item.value / 100.0);
        r.iridescence.thickness = static_cast<float>(iri_thickness_item.value);
        r.iridescence.variation = static_cast<float>(iri_variation_item.value / 100.0);
        r.iridescence.scale = static_cast<float>(iri_scale_item.value);
        {
            const int t = std::clamp(iri_target_item.value, 0, static_cast<int>(PatternTarget::Count));
            r.iridescence.slot_mask = t == 0 ? 0x3u : pattern_slot_mask(static_cast<PatternTarget>(t - 1));
        }
        {
            TextGlowParams& g = r.text_glow;
            g.mode = glow_mode_item.value == static_cast<int>(TextGlowColor::Surface) ? TextGlowColor::Surface : TextGlowColor::Fixed;
            g.color = win::color_item_to_linear(glow_color_item);
            const int t = std::clamp(glow_target_item.value, 0, static_cast<int>(PatternTarget::Count));
            g.slot_mask = t == 0 ? 0x3u : pattern_slot_mask(static_cast<PatternTarget>(t - 1));
            g.pulse_speed = static_cast<float>(glow_pulse_speed_item.value);
            g.pulse_depth = static_cast<float>(glow_pulse_depth_item.value / 100.0);
            g.strength = static_cast<float>(std::max(0.0, glow_strength_item.value) / 100.0) *
                         text_glow_pulse(g, video->object->time);
        }
        r.ao.strength = static_cast<float>(std::clamp(ao_strength_item.value, 0.0, 100.0) / 100.0);
        r.ao.radius = static_cast<float>(ao_radius_item.value);
        r.side_groove.count = static_cast<int>(std::lround(std::clamp(groove_count_item.value, 0.0, static_cast<double>(kMaxSideGrooves))));
        r.side_groove.width = static_cast<float>(groove_width_item.value);
        r.side_groove.depth = static_cast<float>(groove_depth_item.value);
        r.side_groove.darkness = static_cast<float>(std::clamp(groove_dark_item.value, 0.0, 100.0) / 100.0);
        r.side_groove.slot_mask = side_groove_slot_mask(std::clamp(groove_target_item.value, 0, kSideGrooveTargetCount - 1));
        if (r.source && r.source->mesh) r.side_z = r.source->mesh->side_z;
        r.dof.blur = static_cast<float>(std::clamp(dof_blur_item.value, 0.0, static_cast<double>(kDofMaxBlur)));
        r.dof.focus_offset = static_cast<float>(dof_focus_item.value);
        r.dof.focus_range = static_cast<float>(std::max(0.0, dof_range_item.value));
        r.dof.falloff = static_cast<float>(std::max(0.0, dof_falloff_item.value));
        {
            DropShadowParams& sh = r.shadow;
            sh.opacity = static_cast<float>(std::clamp(shadow_opacity_item.value, 0.0, 100.0) / 100.0);
            const auto& c = shadow_color_item.value;
            sh.color = {static_cast<float>(c.r) / 255.0f, static_cast<float>(c.g) / 255.0f, static_cast<float>(c.b) / 255.0f};
            sh.distance = static_cast<float>(shadow_distance_item.value);
            sh.angle_deg = static_cast<float>(shadow_angle_item.value);
            sh.blur = static_cast<float>(shadow_blur_item.value);
        }
        r.culling = culling_item.value;
        const int ow = static_cast<int>(std::lround(out_width_item.value));
        const int oh = static_cast<int>(std::lround(out_height_item.value));
        r.out_width = ow > 0 ? ow : video->scene->width;
        r.out_height = oh > 0 ? oh : video->scene->height;

        const bool measure = measure_item.value;
        g_measure_on.store(measure);
        fm.items += now_ms() - t_mark;

        video->set_image_data(nullptr, r.out_width, r.out_height);
        ID3D11Texture2D* target = video->get_image_texture2d ? video->get_image_texture2d() : nullptr;
        t_mark = now_ms();
        const std::vector<win::DrawItem> draw_items = {resolve_draw_item(r, inst->anim_cache, inst)};
        fm.anim = now_ms() - t_mark;
        // 高品質の縮小: 内部は縦横 k 倍で描く (大きすぎるときは core が k を下げる)
        const int ssaa = supersample_scale(ssaa_item.value, r.out_width, r.out_height, win::kMaxTextureSize);
        win::FrameParams params = frame_params(r, static_cast<float>(r.out_width * ssaa),
                                               static_cast<float>(r.out_height * ssaa), static_cast<float>(ssaa));
        params.msaa = msaa_item.value;
        params.ssaa = ssaa;
        params.measure_gpu = measure;
        win::RenderReport report;
        bool ok = false;
        std::wstring gpu_name;
        {
            const std::lock_guard render_lock(g_render_mutex);
            t_mark = now_ms();
            ok = g_filter_renderer.render(target, draw_items, params, report);
            if (measure && report.cpu_ms >= 0.0) fm.wait = std::max(0.0, now_ms() - t_mark - report.cpu_ms);
            if (measure) gpu_name = g_filter_renderer.adapter_name();
            if (inst == &local) g_filter_renderer.forget(inst);
        }

        // シーンチェンジ・モーションブラー用の参照フレームは覚えない
        if (inst != &local && !(video->scene && video->scene->is_reference_frame())) {
            remember_frame(inst->handle, video->object->frame_s + video->object->frame, r);
        }
        if (g_window) PostMessageW(g_window, WM_APP_RENDERED, 0, reinterpret_cast<LPARAM>(inst->handle));

        // 失敗は常に、それ以外は「ログ出力」のときだけ。同じ内容は繰り返さない
        std::wstring line;
        if (!ok) {
            line = L"[text3d_b] 描画に失敗: " + report.error;
        } else if (log_item.value) {
            line = format(L"[text3d_b] 描画 %dx%d msaa=%d triangles=%zu state=%ls", r.out_width, r.out_height, report.msaa_used,
                          report.triangles, report.state_unchanged ? L"unchanged" : report.state_diff.c_str());
            if (report.shader_compile_ms >= 0.0) line += format(L" shader=%.1fms", report.shader_compile_ms);
            if (report.env_upload_ms >= 0.0) line += format(L" env=%.1fms", report.env_upload_ms);
            if (report.ssaa_used > 1) line += format(L" ssaa=%dx%d", report.ssaa_used, report.ssaa_used);
        }
        if (!line.empty() && line != inst->last_log) {
            inst->last_log = line;
            if (ok) log_info(line); else log_warn(line);
        }
        if (measure && ok) add_frame_measure(fm, report, r.out_width, r.out_height, gpu_name);
        return ok;
    } catch (...) {
        log_warn(L"[text3d_b] func_proc_video で例外が発生しました");
        return false;
    }
}

FILTER_PLUGIN_TABLE filter_plugin_table = {
    FILTER_PLUGIN_TABLE::FLAG_VIDEO | FILTER_PLUGIN_TABLE::FLAG_INPUT | FILTER_PLUGIN_TABLE::FLAG_USERDATA,
    kFilterName,
    L"3Dテキスト",
    L"text3d_b v0.26.0 (S0 measure)",
    items,
    func_proc_video,
    nullptr,
    func_create,
    func_destroy,
};

//---------------------------------------------------------------------
//	ウィンドウ「3Dテキスト エディタ」
//---------------------------------------------------------------------
struct EditorState {
    HWND window = nullptr;
    HWND view = nullptr;
    HWND live_check = nullptr;
    HWND reset_button = nullptr;
    HWND status = nullptr;

    // 自前のデバイス (本体のデバイスは本体の描画スレッドと同時に使うと安全か分からないため使わない)
    ComPtr<ID3D11Device> device;
    ComPtr<IDXGISwapChain1> swap_chain;
    win::Renderer renderer;
    std::wstring device_error;

    OBJECT_HANDLE focus = nullptr;  // 選択中のオブジェクト
    bool focus_is_ours = false;     // 「3Dテキスト（質感）」を持っているか
    int edit_state = EDIT_HANDLE::EDIT_STATE_EDIT;

    // ドラッグ中の上書き
    enum class Drag { None, Rotate, Orbit } drag = Drag::None;
    POINT drag_start{};
    RenderedObject drag_base;  // ドラッグ開始時の値
    // ドラッグ開始時の X軸回転・Y軸回転 の設定値の文字列 (移動を付けたまま、ずらす量だけ足して書き戻す)
    std::string drag_base_rx_text, drag_base_ry_text;
    RenderedObject live;       // 表示中の値 (ドラッグ中はこちらを描く)
    bool has_live = false;
    std::chrono::steady_clock::time_point last_live_commit{};

    std::wstring last_commit;
    bool initialized = false;
    int shown_frame = -1;  // 表示中のフレーム (シーン基準)
    AnimCache anim_cache;  // 文字アニメをかけた頂点
    // 再生中: 開始時のカーソルの位置。カーソル (get_edit_info().frame) が再生に合わせて動かない場合は
    // 「フィルタが最後に描いたフレーム」を表示する (12/08 ゆむさん報告: 文字アニメを付けて再生するとエディタが動かない)
    int play_start_cursor = -1;
    bool play_cursor_moved = false;
    bool play_cursor_logged = false;
};
EditorState g_ed;

void set_status() {
    if (!g_ed.status) return;
    std::wstring s = !g_ed.focus           ? L"オブジェクトを選んでください"
                     : !g_ed.focus_is_ours ? L"選択中のオブジェクトは「3Dテキスト（質感）」ではありません"
                                           : L"左ドラッグ: 文字を回す / 右ドラッグ: 視点を回す / ホイール: 近づく・離れる";
    if (g_ed.edit_state == EDIT_HANDLE::EDIT_STATE_PLAY) s = L"再生中は操作できません";
    if (g_ed.edit_state == EDIT_HANDLE::EDIT_STATE_SAVE) s = L"出力中は操作できません";
    if (!g_ed.last_commit.empty()) s += L" | " + g_ed.last_commit;
    if (!g_ed.device_error.empty()) s += L" | " + g_ed.device_error;
    SetWindowTextW(g_ed.status, s.c_str());
}

bool ensure_view_device() {
    if (g_ed.swap_chain) return true;
    if (!g_ed.device_error.empty()) return false;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                                   static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION, &g_ed.device, nullptr, nullptr);
    if (FAILED(hr)) {
        g_ed.device_error = format(L"D3D11CreateDevice 失敗 hr=0x%08lX", static_cast<unsigned long>(hr));
        log_warn(L"[text3d_b] " + g_ed.device_error);
        return false;
    }
    ComPtr<IDXGIDevice> dxgi_device;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    hr = g_ed.device.As(&dxgi_device);
    if (SUCCEEDED(hr)) hr = dxgi_device->GetAdapter(&adapter);
    if (SUCCEEDED(hr)) hr = adapter->GetParent(IID_PPV_ARGS(&factory));
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    if (SUCCEEDED(hr)) hr = factory->CreateSwapChainForHwnd(g_ed.device.Get(), g_ed.view, &desc, nullptr, nullptr, &g_ed.swap_chain);
    if (FAILED(hr)) {
        g_ed.device_error = format(L"スワップチェーン作成 失敗 hr=0x%08lX", static_cast<unsigned long>(hr));
        log_warn(L"[text3d_b] " + g_ed.device_error);
        g_ed.device.Reset();
        return false;
    }
    return true;
}

// 本体の現在のフレーム (タイムラインのカーソル。シーン基準)。取れなければ -1
int cursor_frame() {
    if (!g_edit || !g_edit->get_edit_info) return -1;
    EDIT_INFO info{};
    g_edit->get_edit_info(&info, static_cast<int>(sizeof(info)));
    return info.frame;
}

// 表示する値: ドラッグ中は手元の値、それ以外はフィルタが現在のフレームで描いた値
bool current_object(RenderedObject& out) {
    if (g_ed.has_live) {
        out = g_ed.live;
        return true;
    }
    if (!g_ed.focus || !g_ed.focus_is_ours) return false;
    const int cursor = cursor_frame();
    int frame = cursor;
    if (g_ed.edit_state == EDIT_HANDLE::EDIT_STATE_PLAY) {
        if (cursor != g_ed.play_start_cursor) g_ed.play_cursor_moved = true;
        // カーソルが動かない間は、フィルタが最後に描いたフレーム (先読みの分だけ少し先を見せることがある)
        if (!g_ed.play_cursor_moved) frame = -1;
    }
    g_ed.shown_frame = cursor;
    return find_frame(g_ed.focus, frame, out);
}

void refresh_focus();

void render_view() {
    if (!g_ed.initialized) {
        // WM_SHOWWINDOW が来ない表示のされ方でも、最初の描画で一度だけ調べる
        g_ed.initialized = true;
        refresh_focus();
    }
    if (!g_ed.view || !ensure_view_device()) return;
    RECT rc{};
    GetClientRect(g_ed.view, &rc);
    const UINT w = static_cast<UINT>(std::max<LONG>(rc.right - rc.left, 1));
    const UINT h = static_cast<UINT>(std::max<LONG>(rc.bottom - rc.top, 1));
    DXGI_SWAP_CHAIN_DESC1 desc{};
    g_ed.swap_chain->GetDesc1(&desc);
    if (desc.Width != w || desc.Height != h) g_ed.swap_chain->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0);

    ComPtr<ID3D11Texture2D> back;
    if (FAILED(g_ed.swap_chain->GetBuffer(0, IID_PPV_ARGS(&back)))) return;

    RenderedObject r;
    std::vector<win::DrawItem> draw_items;
    if (current_object(r)) {
        win::DrawItem item = resolve_draw_item(r, g_ed.anim_cache, &g_ed);
        if (item.vertices) draw_items.push_back(item);
    }
    // 出力 (シーンの大きさ) と同じ写り方になるよう、ウィンドウの高さに合わせて焦点距離を縮める
    // (焦点距離も同じ倍率にするので、すき間の陰りの範囲も出力と一致する)
    const float scale = r.out_height > 0 ? static_cast<float>(h) / static_cast<float>(r.out_height) : 1.0f;
    win::FrameParams params = frame_params(r, static_cast<float>(w), static_cast<float>(h), scale);
    // 出力の px で決める量 (影の距離・ぼかし、被写界深度のぼけ) も表示の倍率に合わせる
    params.shadow.distance *= scale;
    params.shadow.blur *= scale;
    params.dof.blur *= scale;
    params.guard = win::StateGuard::Manual;  // 自前のデバイスなので退避は不要だが、軽い方で
    const bool measure = g_measure_on.load();
    params.measure_gpu = measure;
    win::RenderReport report;
    g_ed.renderer.render(back.Get(), draw_items, params, report);
    if (measure) add_editor_measure(report.cpu_ms, report.gpu_ms >= 0.0 ? report.gpu_ms : report.gpu_wall_ms);
    back.Reset();
    g_ed.swap_chain->Present(1, 0);
}

// call_edit_section で書き戻す (Undo できる)。live: ドラッグ中の途中経過。
// 回転はドラッグ開始時の設定値の文字列に「回した量」を足して書く。移動 (中間点・直線移動など) を付けていても、
// 移動はそのまま全体がずれる (12/07 ゆむさん報告: 一定の値で上書きして移動が消えていた)
void commit(const RenderedObject& r, bool live, bool write_rotation) {
    if (!g_edit || !g_ed.focus) return;
    struct Param {
        OBJECT_HANDLE object = nullptr;
        RenderedObject r;
        bool write_rotation = false;
        double drx = 0.0, dry = 0.0;
        std::string base_rx, base_ry;
        bool ok_effect = false, ok_rx = true, ok_ry = true, ok_view = false;
    } p;
    p.object = g_ed.focus;
    p.r = r;
    p.write_rotation = write_rotation;
    p.drx = static_cast<double>(r.rx) - static_cast<double>(g_ed.drag_base.rx);
    p.dry = static_cast<double>(r.ry) - static_cast<double>(g_ed.drag_base.ry);
    p.base_rx = g_ed.drag_base_rx_text;
    p.base_ry = g_ed.drag_base_ry_text;
    const bool called = g_edit->call_edit_section_param(&p, [](void* param, EDIT_SECTION* edit) {
        auto& q = *static_cast<Param*>(param);
        EFFECT_HANDLE effect = edit->find_effect ? edit->find_effect(q.object, kFilterName) : nullptr;
        q.ok_effect = effect != nullptr;
        if (!effect) return;
        if (q.write_rotation) {
            const auto write = [&](LPCWSTR item, const std::string& base, double delta) {
                if (std::abs(delta) < 1e-6) return true;
                // 開始時の文字列が取れていなければ、今の値を読み直す
                std::string text = base;
                if (text.empty() && edit->get_effect_item_value) {
                    const char* now = edit->get_effect_item_value(effect, item);
                    if (now) text = now;
                }
                const auto shifted = offset_track_value(text, delta, 2, -3600.0, 3600.0);
                return shifted && edit->set_effect_item_value(effect, item, shifted->c_str());
            };
            q.ok_rx = write(kItemRotX, q.base_rx, q.drx);
            q.ok_ry = write(kItemRotY, q.base_ry, q.dry);
        }
        ViewData v = q.r.view;
        q.ok_view = edit->set_effect_data_value(effect, kItemView, &v, static_cast<int>(sizeof(v)));
    });
    const bool ok = called && p.ok_effect && p.ok_rx && p.ok_ry && p.ok_view;
    g_ed.last_commit = ok ? L"" : !called ? L"書き戻せませんでした (再生・出力・ドラッグ中?)" : L"書き戻しに一部失敗";
    if (!ok && !live) {
        log_warn(format(L"[text3d_b] 書き戻しに失敗 called=%d effect=%d rx=%d ry=%d view=%d", called ? 1 : 0,
                        p.ok_effect ? 1 : 0, p.ok_rx ? 1 : 0, p.ok_ry ? 1 : 0, p.ok_view ? 1 : 0));
    }
    set_status();
}

// ドラッグ開始時の X軸回転・Y軸回転 の設定値の文字列を読む
void read_rotation_texts() {
    g_ed.drag_base_rx_text.clear();
    g_ed.drag_base_ry_text.clear();
    if (!g_edit || !g_edit->call_read_section_param || !g_ed.focus) return;
    struct Param {
        OBJECT_HANDLE object = nullptr;
        std::string rx, ry;
    } p;
    p.object = g_ed.focus;
    g_edit->call_read_section_param(&p, [](void* param, EDIT_SECTION* edit) {
        auto& q = *static_cast<Param*>(param);
        EFFECT_HANDLE effect = edit->find_effect ? edit->find_effect(q.object, kFilterName) : nullptr;
        if (!effect || !edit->get_effect_item_value) return;
        if (const char* v = edit->get_effect_item_value(effect, kItemRotX)) q.rx = v;
        if (const char* v = edit->get_effect_item_value(effect, kItemRotY)) q.ry = v;
    });
    g_ed.drag_base_rx_text = p.rx;
    g_ed.drag_base_ry_text = p.ry;
}

// 選択中のオブジェクトを調べ直す
void refresh_focus() {
    if (!g_edit || !g_edit->call_read_section_param) return;
    struct Param {
        OBJECT_HANDLE focus = nullptr;
        bool ours = false;
    } p;
    g_edit->call_read_section_param(&p, [](void* param, EDIT_SECTION* edit) {
        auto& q = *static_cast<Param*>(param);
        q.focus = edit->get_focus_object ? edit->get_focus_object() : nullptr;
        if (!q.focus) return;
        q.ours = edit->find_effect && edit->find_effect(q.focus, kFilterName) != nullptr;
    });
    if (p.focus != g_ed.focus) g_ed.has_live = false;
    g_ed.focus = p.focus;
    g_ed.focus_is_ours = p.ours;
    if (g_edit->get_edit_state) g_ed.edit_state = g_edit->get_edit_state();
    // 再生中はタイマーで現在のフレームを見て、変わったら描き直す
    if (g_ed.window) {
        if (g_ed.edit_state == EDIT_HANDLE::EDIT_STATE_PLAY) {
            if (g_ed.play_start_cursor < 0) {
                g_ed.play_start_cursor = cursor_frame();
                g_ed.play_cursor_moved = false;
            }
            SetTimer(g_ed.window, kPlayTimer, kPlayTimerMs, nullptr);
        } else {
            // 再生が終わった: カーソルが動いていたかを一度だけログに出す (仮定の確認用)
            if (g_ed.play_start_cursor >= 0 && !g_ed.play_cursor_logged) {
                g_ed.play_cursor_logged = true;
                log_info(g_ed.play_cursor_moved ? L"[text3d_b] 再生中: get_edit_info のカーソルは再生に合わせて動く"
                                                : L"[text3d_b] 再生中: get_edit_info のカーソルは動かない (最後に描いたフレームを表示)");
            }
            g_ed.play_start_cursor = -1;
            KillTimer(g_ed.window, kPlayTimer);
        }
    }
    set_status();
    if (g_ed.view) InvalidateRect(g_ed.view, nullptr, FALSE);
}

// 視点を最初の状態 (正面、距離 1024) に戻す
void reset_view() {
    RenderedObject r;
    if (!current_object(r) || g_ed.edit_state != EDIT_HANDLE::EDIT_STATE_EDIT) return;
    r.view = ViewData{};
    g_ed.live = r;
    g_ed.has_live = true;
    render_view();
    commit(r, false, false);
}

void begin_drag(EditorState::Drag kind, LPARAM lparam) {
    RenderedObject r;
    if (!current_object(r)) return;
    if (g_ed.edit_state != EDIT_HANDLE::EDIT_STATE_EDIT) {
        g_ed.last_commit = L"再生・出力中は操作できません";
        set_status();
        return;
    }
    g_ed.drag = kind;
    g_ed.drag_start = {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
    g_ed.drag_base = r;
    g_ed.live = r;
    g_ed.has_live = true;
    if (kind == EditorState::Drag::Rotate) read_rotation_texts();
    SetCapture(g_ed.view);
}

void update_drag(LPARAM lparam) {
    if (g_ed.drag == EditorState::Drag::None) return;
    const float dx = static_cast<float>(GET_X_LPARAM(lparam) - g_ed.drag_start.x);
    const float dy = static_cast<float>(GET_Y_LPARAM(lparam) - g_ed.drag_start.y);
    g_ed.live = g_ed.drag_base;
    if (g_ed.drag == EditorState::Drag::Rotate) {
        g_ed.live.ry = g_ed.drag_base.ry - dx * 0.5f;
        g_ed.live.rx = g_ed.drag_base.rx + dy * 0.5f;
    } else {
        g_ed.live.view.yaw = g_ed.drag_base.view.yaw + dx * 0.3f;
        g_ed.live.view.pitch = std::clamp(g_ed.drag_base.view.pitch + dy * 0.3f, -89.0f, 89.0f);
    }
    render_view();
    // 「ドラッグ中も反映」: 100ms ごとに書き戻す (Undo が細かく積まれる)
    const auto now = std::chrono::steady_clock::now();
    if (Button_GetCheck(g_ed.live_check) == BST_CHECKED && now - g_ed.last_live_commit > std::chrono::milliseconds(100)) {
        g_ed.last_live_commit = now;
        commit(g_ed.live, true, g_ed.drag == EditorState::Drag::Rotate);
    }
}

void end_drag() {
    if (g_ed.drag == EditorState::Drag::None) return;
    const bool rotate = g_ed.drag == EditorState::Drag::Rotate;
    g_ed.drag = EditorState::Drag::None;
    ReleaseCapture();
    commit(g_ed.live, false, rotate);
    // 書き戻した値はフィルタが描き直したときにレジストリへ戻る。それまでは手元の値を見せ続ける
}

LRESULT CALLBACK view_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            BeginPaint(hwnd, &ps);
            EndPaint(hwnd, &ps);
            render_view();
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_SIZE:
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_LBUTTONDOWN:
            begin_drag(EditorState::Drag::Rotate, lparam);
            return 0;
        case WM_RBUTTONDOWN:
            begin_drag(EditorState::Drag::Orbit, lparam);
            return 0;
        case WM_MOUSEMOVE:
            update_drag(lparam);
            return 0;
        case WM_LBUTTONUP:
        case WM_RBUTTONUP:
            end_drag();
            return 0;
        case WM_CAPTURECHANGED:
            if (g_ed.drag != EditorState::Drag::None && reinterpret_cast<HWND>(lparam) != hwnd) end_drag();
            return 0;
        case WM_MOUSEWHEEL: {
            RenderedObject r;
            if (!current_object(r) || g_ed.edit_state != EDIT_HANDLE::EDIT_STATE_EDIT) return 0;
            const float steps = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wparam)) / WHEEL_DELTA;
            r.view.distance = std::clamp(r.view.distance * std::pow(0.9f, steps), 100.0f, 20000.0f);
            g_ed.live = r;
            g_ed.has_live = true;
            render_view();
            commit(r, false, false);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
        case WM_CREATE: {
            const HINSTANCE inst = reinterpret_cast<LPCREATESTRUCTW>(lparam)->hInstance;
            g_ed.live_check = CreateWindowExW(0, L"BUTTON", L"ドラッグ中も反映", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 6, 5,
                                              140, 20, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_LIVE)), inst,
                                              nullptr);
            g_ed.reset_button = CreateWindowExW(0, L"BUTTON", L"視点を戻す", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 150, 4,
                                                90, 22, hwnd,
                                                reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_RESET_VIEW)), inst, nullptr);
            g_ed.status = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP, 248, 7, 2000, 18, hwnd,
                                          reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_STATUS)), inst, nullptr);
            const HFONT font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
            SendMessageW(g_ed.live_check, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
            SendMessageW(g_ed.reset_button, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
            SendMessageW(g_ed.status, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
            g_ed.view = CreateWindowExW(0, kViewClass, L"", WS_CHILD | WS_VISIBLE, 0, kBarHeight, 100, 100, hwnd, nullptr, inst,
                                        nullptr);
            return 0;
        }
        case WM_SIZE: {
            const int w = LOWORD(lparam), h = HIWORD(lparam);
            if (g_ed.view) MoveWindow(g_ed.view, 0, kBarHeight, w, std::max(h - kBarHeight, 1), TRUE);
            return 0;
        }
        case WM_SHOWWINDOW:
            if (wparam) refresh_focus();
            break;
        case WM_COMMAND:
            if (LOWORD(wparam) == IDC_RESET_VIEW && HIWORD(wparam) == BN_CLICKED) {
                reset_view();
                return 0;
            }
            break;
        case WM_APP_EVENT: {
            const int type = static_cast<int>(wparam);
            if (type == static_cast<int>(EVENT_TYPE::CHANGE_FOCUS_OBJECT) ||
                type == static_cast<int>(EVENT_TYPE::CHANGE_EDIT_STATE) ||
                type == static_cast<int>(EVENT_TYPE::UPDATE_OBJECT)) {
                refresh_focus();
            } else if (type == static_cast<int>(EVENT_TYPE::CHANGE_EDIT_FRAME)) {
                // カーソルが動いた: そのフレームの内容を表示する
                if (g_ed.drag == EditorState::Drag::None) g_ed.has_live = false;
                if (g_ed.view) InvalidateRect(g_ed.view, nullptr, FALSE);
            } else {
                set_status();
            }
            return 0;
        }
        case WM_TIMER:
            if (wparam == kPlayTimer && g_ed.view && cursor_frame() != g_ed.shown_frame) {
                InvalidateRect(g_ed.view, nullptr, FALSE);
            }
            return 0;
        case WM_APP_RENDERED:
            // フィルタが描き直した: ドラッグしていなければ、レジストリの値 (= 書き戻した結果) を表示する
            if (g_ed.drag == EditorState::Drag::None) g_ed.has_live = false;
            if (reinterpret_cast<OBJECT_HANDLE>(lparam) == g_ed.focus) InvalidateRect(g_ed.view, nullptr, FALSE);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

// イベント通知スレッドから呼ばれる。call_edit_section は使えないので、ウィンドウのスレッドへ渡す
void on_event(void* param) {
    const auto type = static_cast<WPARAM>(reinterpret_cast<INT_PTR>(param));
    if (g_window) PostMessageW(g_window, WM_APP_EVENT, type, 0);
}

void create_window(HOST_APP_TABLE* host) {
    const HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpfnWndProc = view_proc;
    wc.lpszClassName = kViewClass;
    if (!RegisterClassExW(&wc)) return;
    wc.lpfnWndProc = window_proc;
    wc.lpszClassName = kWindowClass;
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    if (!RegisterClassExW(&wc)) return;
    // 親を指定せずに WS_CHILD は作れないので WS_POPUP で作る (SDK サンプル WindowClient.cpp と同じ)
    g_window = CreateWindowExW(0, kWindowClass, kWindowName, WS_POPUP, CW_USEDEFAULT, CW_USEDEFAULT, 640, 480, nullptr,
                               nullptr, inst, nullptr);
    if (!g_window) return;
    g_ed.window = g_window;
    host->register_window_client(kWindowName, g_window);
}

}  // namespace

//---------------------------------------------------------------------
//	公開関数
//---------------------------------------------------------------------
COMMON_PLUGIN_TABLE common_plugin_table = {
    L"3Dテキスト（質感）",
    L"text3d_b v0.26.0 (S0 measure)",
};

EXTERN_C __declspec(dllexport) void InitializeLogger(LOG_HANDLE* logger) { g_logger = logger; }

EXTERN_C __declspec(dllexport) bool InitializePlugin(DWORD version) {
    g_dwrite = text3d::win::create_dwrite_factory();
    log_info(format(L"[text3d_b] InitializePlugin host_version=%lu", static_cast<unsigned long>(version)));
    return true;
}

EXTERN_C __declspec(dllexport) void UninitializePlugin() {
    if (g_env_warmup.joinable()) g_env_warmup.join();
    {
        const std::lock_guard lock(g_render_mutex);
        g_filter_renderer.reset();
    }
    g_ed.renderer.reset();
    g_ed.swap_chain.Reset();
    g_ed.device.Reset();
    g_dwrite.Reset();
}

EXTERN_C __declspec(dllexport) COMMON_PLUGIN_TABLE* GetCommonPluginTable(void) { return &common_plugin_table; }

EXTERN_C __declspec(dllexport) void RegisterPlugin(HOST_APP_TABLE* host) {
    host->register_filter_plugin(&filter_plugin_table);
    g_edit = host->create_edit_handle();
    create_window(host);
    if (host->register_event_listener) {
        for (EVENT_TYPE t : {EVENT_TYPE::UPDATE_OBJECT, EVENT_TYPE::CHANGE_EDIT_FRAME, EVENT_TYPE::CHANGE_FOCUS_OBJECT,
                             EVENT_TYPE::CHANGE_EDIT_STATE}) {
            host->register_event_listener(t, reinterpret_cast<void*>(static_cast<INT_PTR>(t)), on_event);
        }
    }
    // 既定の環境マップ (CPU で数百 ms) を先に作っておく。最初の描画で使うときは出来上がりを待つ (static の初期化)
    try {
        g_env_warmup = std::thread([] { text3d::win::default_environment(); });
    } catch (...) {
        // スレッドを作れなければ最初の描画で作る
    }
    if (!g_window) log_warn(L"[text3d_b] エディタのウィンドウを作れませんでした");
}
