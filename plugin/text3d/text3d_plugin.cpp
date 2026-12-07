//----------------------------------------------------------------------------------
//	3Dテキスト メディアオブジェクト (text3d.auf2) フェーズA2: 押し出し + ベベル + 面ごとの色
//
//	文字列 → (DirectWrite) アウトライン → (core) 平坦化・三角形分割・ベベル・押し出し → 面ごとの色 → draw_poly
//
//	描画方式 (フェーズ0の検証結果と決定、docs/phase0-spike.md):
//	  - カメラ制御あり: 深度テスト・透視・光源は本体の draw_poly に任せる。頂点色に陰影は焼き込まない
//	  - カメラ制御なし: 深度テストが無いので、裏面カリング ON + core で奥→手前に並べ替えてから描く。
//	                    本体の光源も当たらないので、簡易陰影を頂点色に焼き込む (設定で OFF にできる)
//
//	ロジックは text3d_core に置き、ここは SDK・DirectWrite との受け渡しだけにする。
//----------------------------------------------------------------------------------
#include "aviutl2_sdk.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <mutex>
#include <string>
#include <vector>

#include "dwrite_glyph_source.hpp"
#include "text3d/material.hpp"
#include "text3d/render_order.hpp"
#include "text3d/shading.hpp"
#include "text3d/text_mesh.hpp"

namespace {

using namespace text3d;
using Microsoft::WRL::ComPtr;

//---------------------------------------------------------------------
//	設定項目
//---------------------------------------------------------------------
FILTER_ITEM_SELECT::ITEM align_list[] = {
    {L"左揃え", static_cast<int>(Align::Left)},
    {L"中央揃え", static_cast<int>(Align::Center)},
    {L"右揃え", static_cast<int>(Align::Right)},
    {nullptr, 0},
};
FILTER_ITEM_SELECT::ITEM bevel_sides_list[] = {
    {L"なし", static_cast<int>(BevelSides::None)},
    {L"前面のみ", static_cast<int>(BevelSides::Front)},
    {L"前面と背面", static_cast<int>(BevelSides::Both)},
    {nullptr, 0},
};
FILTER_ITEM_SELECT::ITEM bevel_profile_list[] = {
    {L"平ら", static_cast<int>(BevelProfile::Flat)},
    {L"丸み", static_cast<int>(BevelProfile::Round)},
    {L"くぼみ", static_cast<int>(BevelProfile::Concave)},
    {nullptr, 0},
};

auto text_item = FILTER_ITEM_TEXT(L"テキスト", L"3D Text");
auto font_item = FILTER_ITEM_FONT(L"フォント", L"MS UI Gothic");  // 既定値は SDK の例と同じ
auto size_item = FILTER_ITEM_TRACK(L"サイズ", 100.0, 1.0, 2000.0, 0.1);
auto letter_spacing_item = FILTER_ITEM_TRACK(L"字間", 0.0, -1000.0, 1000.0, 0.1);
auto line_spacing_item = FILTER_ITEM_TRACK(L"行間", 0.0, -1000.0, 1000.0, 0.1);
auto align_item = FILTER_ITEM_SELECT(L"揃え", static_cast<int>(Align::Center), align_list);
auto separator_extrude = FILTER_ITEM_SEPARATOR(L"押し出し");
auto depth_item = FILTER_ITEM_TRACK(L"奥行き", 30.0, 0.0, 2000.0, 0.1);
auto tolerance_item = FILTER_ITEM_TRACK(L"曲線の許容誤差", 0.25, 0.01, 10.0, 0.01);
auto smooth_item = FILTER_ITEM_TRACK(L"側面の平滑化角度", 30.0, 0.0, 90.0, 0.1);
auto separator_bevel = FILTER_ITEM_SEPARATOR(L"ベベル");
auto bevel_sides_item = FILTER_ITEM_SELECT(L"ベベル", static_cast<int>(BevelSides::Front), bevel_sides_list);
auto bevel_profile_item = FILTER_ITEM_SELECT(L"ベベルの形", static_cast<int>(BevelProfile::Round), bevel_profile_list);
auto bevel_width_item = FILTER_ITEM_TRACK(L"ベベルの幅", 4.0, 0.0, 200.0, 0.1);
auto bevel_depth_item = FILTER_ITEM_TRACK(L"ベベルの深さ", 4.0, 0.0, 1000.0, 0.1);
auto bevel_segments_item = FILTER_ITEM_TRACK(L"ベベルの段数", 4.0, 1.0, static_cast<double>(kMaxBevelSegments), 1.0);
auto separator_color = FILTER_ITEM_SEPARATOR(L"色");
auto front_color_item = FILTER_ITEM_COLOR(L"前面の色", 0xffffff);
auto bevel_color_item = FILTER_ITEM_COLOR(L"ベベルの色", 0xd2d7de);
auto side_color_item = FILTER_ITEM_COLOR(L"側面の色", 0x8c96a5);
auto back_color_item = FILTER_ITEM_COLOR(L"背面の色", 0xffffff);
auto separator_render = FILTER_ITEM_SEPARATOR(L"描画");
auto shading_item = FILTER_ITEM_CHECK(L"簡易陰影 (カメラ制御なし時)", true);
auto shine_item = FILTER_ITEM_TRACK(L"光沢度", 0.5, 0.0, 1.0, 0.01);
auto log_item = FILTER_ITEM_CHECK(L"ログ出力", true);

void* items[] = {
    &text_item,
    &font_item,
    &size_item,
    &letter_spacing_item,
    &line_spacing_item,
    &align_item,
    &separator_extrude,
    &depth_item,
    &tolerance_item,
    &smooth_item,
    &separator_bevel,
    &bevel_sides_item,
    &bevel_profile_item,
    &bevel_width_item,
    &bevel_depth_item,
    &bevel_segments_item,
    &separator_color,
    &front_color_item,
    &bevel_color_item,
    &side_color_item,
    &back_color_item,
    &separator_render,
    &shading_item,
    &shine_item,
    &log_item,
    nullptr,
};

// カメラ制御なしの簡易陰影: 左上手前からの光 (視点座標で光が進む向き)。環境光の割合
constexpr Vec3 kLightDirView{1.0f, 1.0f, 1.0f};
constexpr float kAmbient = 0.35f;
// 1回の draw_poly に渡す頂点数の上限 (SDK に上限の記載は無い。念のため分けて渡す。3 の倍数)
constexpr int kMaxVerticesPerDraw = 60000;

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
    wchar_t buf[1024];
    std::swprintf(buf, std::size(buf), fmt, args...);
    return buf;
}

//---------------------------------------------------------------------
//	エフェクトのインスタンスごとのキャッシュ (FLAG_USERDATA)
//---------------------------------------------------------------------
struct Instance {
    std::mutex mutex;
    std::wstring key;  // メッシュを作ったときの設定値
    TextMesh mesh;
    std::wstring last_state_log;
};

void* func_create(int64_t) {
    try {
        return new Instance();
    } catch (...) {
        return nullptr;
    }
}

void func_destroy(int64_t, void* userdata) { delete static_cast<Instance*>(userdata); }

int bevel_segments() {
    return std::clamp(static_cast<int>(std::lround(bevel_segments_item.value)), 1, kMaxBevelSegments);
}

ColorRGBA to_color(const FILTER_ITEM_COLOR::VALUE& v) {
    return {static_cast<float>(v.r) / 255.0f, static_cast<float>(v.g) / 255.0f, static_cast<float>(v.b) / 255.0f, 1.0f};
}

std::u16string to_u16(const wchar_t* s) {
    std::u16string out;
    if (!s) return out;
    for (; *s; ++s) out.push_back(static_cast<char16_t>(*s));
    return out;
}

// メッシュの形に関わる設定値をまとめた文字列 (変わったら作り直す)。
// 色は描く直前に付けるので含めない (色を変えても・動かしてもメッシュは作り直さない)
std::wstring mesh_key() {
    std::wstring key = format(L"%.4f|%.4f|%.4f|%d|%.4f|%.4f|%.4f|%d|%d|%.4f|%.4f|%d|", size_item.value,
                              letter_spacing_item.value, line_spacing_item.value, align_item.value, depth_item.value,
                              tolerance_item.value, smooth_item.value, bevel_sides_item.value, bevel_profile_item.value,
                              bevel_width_item.value, bevel_depth_item.value, bevel_segments());
    key += font_item.value ? font_item.value : L"";
    key += L'\x1f';
    key += text_item.value ? text_item.value : L"";
    return key;
}

void rebuild_mesh(FILTER_PROC_VIDEO* video, Instance& inst, std::wstring key) {
    const auto t0 = std::chrono::steady_clock::now();
    inst.key = std::move(key);
    inst.mesh = TextMesh{};

    // フォントの取得 (設計ドキュメントの未確定点 #4: フィルタ処理中に get_font() を呼べるか)。
    // 戻り値の寿命は SDK に書かれていないので、この関数の中でだけ使う (DWriteGlyphSource が自前の参照を持つ)
    const wchar_t* font_name = font_item.value ? font_item.value : L"";
    IDWriteFont* host_font = (video->edit && video->edit->get_font) ? video->edit->get_font(font_name) : nullptr;
    ComPtr<IDWriteFont> system_font;
    IDWriteFont* font = host_font;
    if (!font) {
        system_font = win::find_system_font(g_dwrite.Get(), font_name);
        font = system_font.Get();
    }
    if (!font) {
        log_warn(format(L"[text3d] フォントが見つかりません: '%ls' (get_font=null, システムのフォントにも無し)", font_name));
        return;
    }

    win::DWriteGlyphSource source(g_dwrite.Get(), font, static_cast<float>(size_item.value),
                                  static_cast<float>(tolerance_item.value));
    if (!source.valid()) {
        log_warn(format(L"[text3d] フォントを開けません: '%ls'", font_name));
        return;
    }

    TextMeshParams params;
    params.layout.letter_spacing = static_cast<float>(letter_spacing_item.value);
    params.layout.line_spacing = static_cast<float>(line_spacing_item.value);
    params.layout.align = static_cast<Align>(std::clamp(align_item.value, 0, 2));
    params.extrude.depth = static_cast<float>(depth_item.value);
    params.extrude.smooth_angle_deg = static_cast<float>(smooth_item.value);
    params.extrude.bevel.sides = static_cast<BevelSides>(std::clamp(bevel_sides_item.value, 0, 2));
    params.extrude.bevel.profile = static_cast<BevelProfile>(std::clamp(bevel_profile_item.value, 0, 2));
    params.extrude.bevel.width = static_cast<float>(bevel_width_item.value);
    params.extrude.bevel.depth = static_cast<float>(bevel_depth_item.value);
    params.extrude.bevel.segments = bevel_segments();

    const std::u32string text = utf16_to_utf32(to_u16(text_item.value));
    inst.mesh = build_text_mesh(text, source, params);

    if (log_item.value) {
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        const BevelParams& bp = params.extrude.bevel;
        log_info(format(L"[text3d] メッシュ作成 font='%ls' get_font=%ls(%p) chars=%zu glyphs=%zu triangles=%zu "
                        L"bevel=%d/%d/w%.1f/d%.1f/seg%d fallback=%d missing=%d failed=%zu time=%.1fms thread=%lu",
                        font_name, host_font ? L"ok" : L"null→system", static_cast<void*>(host_font), text.size(),
                        inst.mesh.glyphs.size(), inst.mesh.triangle_count, static_cast<int>(bp.sides),
                        static_cast<int>(bp.profile), static_cast<double>(bp.width), static_cast<double>(bp.depth),
                        bp.segments, source.fallback_count(), source.missing_count(), inst.mesh.failed_glyphs, ms,
                        static_cast<unsigned long>(GetCurrentThreadId())));
    }
}

// カメラ制御なしのときの、オブジェクト座標 → 視点座標の回転。
// 仮定: 回転 = 画像出力項目 (標準描画) の rx/ry/rz + video->param の rx/ry/rz (SDK のコメントでは param は相対値)。
//       合成順は core の rotation_xyz (X→Y→Z)。Y 単独は本体と一致を確認済み、複数軸の合成順は未確認。
//       グループ制御の回転は含めていない
Mat3 view_rotation(FILTER_PROC_VIDEO* video, float (&r)[6]) {
    OBJECT_IMAGE_PARAM out{};
    if (video->get_output_image_param &&
        video->get_output_image_param(nullptr, 0.0, &out, static_cast<int>(sizeof(out)))) {
        r[0] = out.rx;
        r[1] = out.ry;
        r[2] = out.rz;
    }
    if (video->param) {
        r[3] = video->param->rx;
        r[4] = video->param->ry;
        r[5] = video->param->rz;
    }
    return rotation_xyz(r[0] + r[3], r[1] + r[4], r[2] + r[5]);
}

bool draw_triangles(FILTER_PROC_VIDEO* video, const TriangleList& tris) {
    bool ok = true;
    std::vector<VERTEX_COLOR_NORM> v;
    for (size_t first = 0; first < tris.size(); first += kMaxVerticesPerDraw) {
        const size_t count = std::min(tris.size() - first, static_cast<size_t>(kMaxVerticesPerDraw));
        v.clear();
        v.reserve(count);
        for (size_t i = first; i < first + count; ++i) {
            const MeshVertex& m = tris[i];
            v.push_back({m.pos.x, m.pos.y, m.pos.z, m.color.r, m.color.g, m.color.b, m.color.a, m.normal.x, m.normal.y,
                         m.normal.z});
        }
        ok = video->draw_poly(VERTEX_TYPE::TRIANGLE_COLOR_NORM, v.data(), static_cast<int>(v.size()), nullptr) && ok;
    }
    return ok;
}

void draw(FILTER_PROC_VIDEO* video, Instance& inst) {
    const CAMERA_MODE camera = video->get_camera_mode ? video->get_camera_mode() : CAMERA_MODE::OFF;
    const bool use_camera = camera != CAMERA_MODE::OFF;
    const TextMesh& mesh = inst.mesh;

    // 本体側の描画状態は毎回明示的に設定する (既定値に依存しない)。
    // 押し出した文字は閉じた立体なので、カメラの有無にかかわらず裏面は描かない
    video->set_culling_state(true);
    video->set_material_shine(static_cast<float>(shine_item.value));

    float rot[6] = {};
    Mat3 view;
    TriangleList tris;
    if (use_camera) {
        tris = concat_triangles(mesh);
    } else {
        view = view_rotation(video, rot);
        tris = painter_order(mesh, view);
    }
    // 面ごとの色は毎回付ける (陰影の焼き込みより前)
    const FaceColors colors{to_color(front_color_item.value), to_color(bevel_color_item.value),
                            to_color(side_color_item.value), to_color(back_color_item.value)};
    apply_face_colors(tris, colors);
    if (!use_camera && shading_item.value) bake_lambert_view(tris, view, kLightDirView, kAmbient);
    const bool ok = draw_triangles(video, tris);

    // 自前描画なのでアンカー枠を自分で設定する (SDK サンプル case 1 と同じ)
    const Bounds& b = mesh.bounds;
    const float extent_x = std::max(std::abs(b.min.x), std::abs(b.max.x)) * 2.0f;
    const float extent_y = std::max(std::abs(b.min.y), std::abs(b.max.y)) * 2.0f;
    video->set_default_anchor(static_cast<int>(std::ceil(extent_x)), static_cast<int>(std::ceil(extent_y)));

    if (log_item.value) {
        // 状態が変わったときだけ出す (毎フレーム出すとログが埋まるため)
        const std::wstring state =
            format(L"camera_mode=%d camera_target=%d draw_poly=%ls rot_output=(%.1f,%.1f,%.1f) rot_param=(%.1f,%.1f,%.1f)",
                   static_cast<int>(camera), video->object->is_camera_target() ? 1 : 0, ok ? L"ok" : L"FAILED",
                   rot[0], rot[1], rot[2], rot[3], rot[4], rot[5]);
        if (state != inst.last_state_log) {
            inst.last_state_log = state;
            log_info(L"[text3d] frame=" + std::to_wstring(video->object->frame) + L" " + state);
        }
    }
}

bool func_proc_video(FILTER_PROC_VIDEO* video) {
    try {
        Instance local;  // userdata が無い場合 (想定外) はキャッシュせずに描く
        Instance* inst = video->userdata ? static_cast<Instance*>(video->userdata) : &local;
        const std::lock_guard lock(inst->mutex);
        std::wstring key = mesh_key();
        if (inst == &local || key != inst->key) rebuild_mesh(video, *inst, std::move(key));
        draw(video, *inst);
    } catch (...) {
        // C の境界を例外で越えない
        log_warn(L"[text3d] func_proc_video で例外が発生しました");
    }
    return false;  // 以降の処理 (標準描画) を中断する。自前で描いたため (SDK サンプルと同じ)
}

FILTER_PLUGIN_TABLE filter_plugin_table = {
    FILTER_PLUGIN_TABLE::FLAG_VIDEO | FILTER_PLUGIN_TABLE::FLAG_INPUT | FILTER_PLUGIN_TABLE::FLAG_USERDATA,
    L"3Dテキスト",
    L"3Dテキスト",
    L"text3d v0.2.0 (PhaseA2: bevel)",
    items,
    func_proc_video,
    nullptr,  // func_proc_audio
    func_create,
    func_destroy,
};

}  // namespace

//---------------------------------------------------------------------
//	公開関数
//---------------------------------------------------------------------
EXTERN_C __declspec(dllexport) void InitializeLogger(LOG_HANDLE* logger) { g_logger = logger; }

EXTERN_C __declspec(dllexport) bool InitializePlugin(DWORD version) {
    g_dwrite = text3d::win::create_dwrite_factory();
    log_info(format(L"[text3d] InitializePlugin host_version=%lu dwrite_factory2=%ls", static_cast<unsigned long>(version),
                    g_dwrite ? L"ok" : L"null (フォントフォールバック無効)"));
    return true;
}

EXTERN_C __declspec(dllexport) void UninitializePlugin() { g_dwrite.Reset(); }

EXTERN_C __declspec(dllexport) FILTER_PLUGIN_TABLE* GetFilterPluginTable(void) { return &filter_plugin_table; }
