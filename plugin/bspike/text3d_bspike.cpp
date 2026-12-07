//----------------------------------------------------------------------------------
//	B方式 検証用メディアオブジェクト (text3d_bspike.auf2) フェーズB1
//
//	自前の D3D11 パイプラインで 3D テキスト / 金属球を描き、オブジェクト画像として出力する。
//	確かめること (設計ドキュメントの検証 #9〜#13、手順は docs/phaseB1-spike.md):
//	  #9  自前描画で本体が壊れないか (デバイスコンテキストの状態の退避・復元)
//	  #10 出力画像に後段のフィルタ (グロー・縁取りなど) が効くか、画像の大きさと位置
//	  #11 本体カメラの設定値を読めるか (get_camera_control_object + エイリアス + get_effect_track_value)
//	  #12 object 画像の画素形式 (GetDesc の Format)。プレビューと書き出しで変わるか
//	  #13 描画時間 (CPU と GPU)
//
//	メッシュは text3d.auf2 と同じ core (押し出し・ベベル) をそのまま使う。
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

#include "../text3d/dwrite_glyph_source.hpp"
#include "d3d_renderer.hpp"
#include "text3d/alias.hpp"
#include "text3d/camera.hpp"
#include "text3d/render_order.hpp"
#include "text3d/text_mesh.hpp"

namespace {

using namespace text3d;
using text3d::win::GpuVertex;
using Microsoft::WRL::ComPtr;

//---------------------------------------------------------------------
//	設定項目
//---------------------------------------------------------------------
FILTER_ITEM_SELECT::ITEM content_list[] = {
    {L"文字", 0},
    {L"金属球", 1},
    {L"文字と金属球", 2},
    {nullptr, 0},
};
FILTER_ITEM_SELECT::ITEM material_list[] = {
    {L"金", 0}, {L"銀", 1}, {L"銅", 2}, {L"クローム", 3}, {L"白 (非金属)", 4}, {nullptr, 0},
};
FILTER_ITEM_SELECT::ITEM view_list[] = {
    {L"質感", 0},
    {L"法線 (確認用)", 1},
    {L"面の種類 (確認用)", 2},
    {nullptr, 0},
};
FILTER_ITEM_SELECT::ITEM msaa_list[] = {
    {L"なし", 1}, {L"2倍", 2}, {L"4倍", 4}, {L"8倍", 8}, {nullptr, 0},
};
FILTER_ITEM_SELECT::ITEM guard_list[] = {
    {L"SwapDeviceContextState", static_cast<int>(win::StateGuard::Swap)},
    {L"手動で退避・復元", static_cast<int>(win::StateGuard::Manual)},
    {nullptr, 0},
};

auto content_item = FILTER_ITEM_SELECT(L"表示するもの", 0, content_list);
auto text_item = FILTER_ITEM_TEXT(L"テキスト", L"大当り");
auto font_item = FILTER_ITEM_FONT(L"フォント", L"MS UI Gothic");
auto size_item = FILTER_ITEM_TRACK(L"サイズ", 200.0, 1.0, 2000.0, 0.1);
auto depth_item = FILTER_ITEM_TRACK(L"奥行き", 40.0, 0.0, 2000.0, 0.1);
auto bevel_width_item = FILTER_ITEM_TRACK(L"ベベルの幅", 6.0, 0.0, 200.0, 0.1);
auto bevel_depth_item = FILTER_ITEM_TRACK(L"ベベルの深さ", 6.0, 0.0, 1000.0, 0.1);
auto bevel_segments_item = FILTER_ITEM_TRACK(L"ベベルの段数", 4.0, 1.0, static_cast<double>(kMaxBevelSegments), 1.0);
auto sphere_radius_item = FILTER_ITEM_TRACK(L"球の半径", 150.0, 1.0, 2000.0, 0.1);

auto separator_transform = FILTER_ITEM_SEPARATOR(L"向き・カメラ (内蔵)");
auto rx_item = FILTER_ITEM_TRACK(L"X軸回転", 0.0, -3600.0, 3600.0, 0.01);
auto ry_item = FILTER_ITEM_TRACK(L"Y軸回転", -20.0, -3600.0, 3600.0, 0.01);
auto rz_item = FILTER_ITEM_TRACK(L"Z軸回転", 0.0, -3600.0, 3600.0, 0.01);
auto focal_item = FILTER_ITEM_TRACK(L"視点距離", 1024.0, 50.0, 10000.0, 1.0);

auto separator_material = FILTER_ITEM_SEPARATOR(L"質感");
auto material_item = FILTER_ITEM_SELECT(L"材質", 0, material_list);
auto roughness_item = FILTER_ITEM_TRACK(L"粗さ", 0.2, 0.0, 1.0, 0.01);
auto exposure_item = FILTER_ITEM_TRACK(L"露出", 1.0, 0.0, 8.0, 0.01);
auto env_rotation_item = FILTER_ITEM_TRACK(L"環境の回転", 0.0, -3600.0, 3600.0, 0.1);
auto key_light_item = FILTER_ITEM_TRACK(L"キーライト", 1.0, 0.0, 8.0, 0.01);
auto view_item = FILTER_ITEM_SELECT(L"表示", 0, view_list);

auto separator_render = FILTER_ITEM_SEPARATOR(L"描画・検証");
auto out_width_item = FILTER_ITEM_TRACK(L"出力の幅", 0.0, 0.0, 8192.0, 1.0, L"シーン");
auto out_height_item = FILTER_ITEM_TRACK(L"出力の高さ", 0.0, 0.0, 8192.0, 1.0, L"シーン");
auto msaa_item = FILTER_ITEM_SELECT(L"アンチエイリアス", 4, msaa_list);
auto culling_item = FILTER_ITEM_CHECK(L"裏面を描かない", true);
auto tonemap_item = FILTER_ITEM_CHECK(L"トーンマップ", true);
auto guard_item = FILTER_ITEM_SELECT(L"状態の退避方式", 0, guard_list);
auto log_item = FILTER_ITEM_CHECK(L"ログ出力", true);
auto camera_log_item = FILTER_ITEM_CHECK(L"本体カメラの値をログ出力", true);
auto timing_item = FILTER_ITEM_CHECK(L"時間計測 (GPU待ちあり)", false);

void* items[] = {
    &content_item,
    &text_item,
    &font_item,
    &size_item,
    &depth_item,
    &bevel_width_item,
    &bevel_depth_item,
    &bevel_segments_item,
    &sphere_radius_item,
    &separator_transform,
    &rx_item,
    &ry_item,
    &rz_item,
    &focal_item,
    &separator_material,
    &material_item,
    &roughness_item,
    &exposure_item,
    &env_rotation_item,
    &key_light_item,
    &view_item,
    &separator_render,
    &out_width_item,
    &out_height_item,
    &msaa_item,
    &culling_item,
    &tonemap_item,
    &guard_item,
    &log_item,
    &camera_log_item,
    &timing_item,
    nullptr,
};

// 何回分の時間をまとめてログに出すか
constexpr int kTimingWindow = 30;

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

std::wstring utf8_to_wide(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(std::max(n, 0)), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

const wchar_t* format_name(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R8G8B8A8_UNORM: return L"R8G8B8A8_UNORM";
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return L"R8G8B8A8_UNORM_SRGB";
        case DXGI_FORMAT_B8G8R8A8_UNORM: return L"B8G8R8A8_UNORM";
        case DXGI_FORMAT_R16G16B16A16_UNORM: return L"R16G16B16A16_UNORM";
        case DXGI_FORMAT_R16G16B16A16_FLOAT: return L"R16G16B16A16_FLOAT";
        case DXGI_FORMAT_R32G32B32A32_FLOAT: return L"R32G32B32A32_FLOAT";
        default: return L"(その他)";
    }
}

//---------------------------------------------------------------------
//	レンダラ (全オブジェクトで共有。func_proc_video は同時に呼ばれない (フェーズ0で観測) が念のため排他)
//---------------------------------------------------------------------
std::mutex g_render_mutex;
win::Renderer g_renderer;

//---------------------------------------------------------------------
//	エフェクトのインスタンスごとのキャッシュ (FLAG_USERDATA)
//---------------------------------------------------------------------
struct Instance {
    std::mutex mutex;
    std::wstring text_key;
    std::vector<GpuVertex> text_vertices;
    Bounds text_bounds;
    std::uint64_t text_version = 0;
    float sphere_radius = -1.0f;
    std::vector<GpuVertex> sphere_vertices;
    std::uint64_t sphere_version = 0;

    std::wstring last_state_log;
    std::wstring last_desc_log;
    std::string last_camera_alias;
    std::wstring last_camera_values;
    int timing_count = 0;
    double cpu_sum = 0.0, cpu_max = 0.0, gpu_sum = 0.0, gpu_max = 0.0;
    int gpu_count = 0;

    // キャッシュキー (頂点バッファの持ち主)。文字と球で分ける
    const void* text_key_ptr() const { return &text_vertices; }
    const void* sphere_key_ptr() const { return &sphere_vertices; }
};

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
        const std::lock_guard lock(g_render_mutex);
        g_renderer.forget(inst->text_key_ptr());
        g_renderer.forget(inst->sphere_key_ptr());
    }
    delete inst;
}

int bevel_segments() {
    return std::clamp(static_cast<int>(std::lround(bevel_segments_item.value)), 1, kMaxBevelSegments);
}

std::u16string to_u16(const wchar_t* s) {
    std::u16string out;
    if (!s) return out;
    for (; *s; ++s) out.push_back(static_cast<char16_t>(*s));
    return out;
}

std::wstring text_mesh_key() {
    std::wstring key = format(L"%.4f|%.4f|%.4f|%.4f|%d|", size_item.value, depth_item.value, bevel_width_item.value,
                              bevel_depth_item.value, bevel_segments());
    key += font_item.value ? font_item.value : L"";
    key += L'\x1f';
    key += text_item.value ? text_item.value : L"";
    return key;
}

void rebuild_text(FILTER_PROC_VIDEO* video, Instance& inst, std::wstring key) {
    const auto t0 = std::chrono::steady_clock::now();
    inst.text_key = std::move(key);
    inst.text_vertices.clear();
    inst.text_bounds = {};
    ++inst.text_version;

    const wchar_t* font_name = font_item.value ? font_item.value : L"";
    IDWriteFont* host_font = (video->edit && video->edit->get_font) ? video->edit->get_font(font_name) : nullptr;
    ComPtr<IDWriteFont> system_font;
    IDWriteFont* font = host_font;
    if (!font) {
        system_font = win::find_system_font(g_dwrite.Get(), font_name);
        font = system_font.Get();
    }
    if (!font) {
        log_warn(format(L"[bspike] フォントが見つかりません: '%ls'", font_name));
        return;
    }
    // 曲線の許容誤差は text3d.auf2 の既定値と同じ 0.25px
    win::DWriteGlyphSource source(g_dwrite.Get(), font, static_cast<float>(size_item.value), 0.25f);
    if (!source.valid()) return;

    TextMeshParams params;
    params.layout.align = Align::Center;
    params.extrude.depth = static_cast<float>(depth_item.value);
    params.extrude.bevel.sides = BevelSides::Front;
    params.extrude.bevel.profile = BevelProfile::Round;
    params.extrude.bevel.width = static_cast<float>(bevel_width_item.value);
    params.extrude.bevel.depth = static_cast<float>(bevel_depth_item.value);
    params.extrude.bevel.segments = bevel_segments();

    const TextMesh mesh = build_text_mesh(utf16_to_utf32(to_u16(text_item.value)), source, params);
    inst.text_vertices = win::to_gpu_vertices(concat_triangles(mesh));
    inst.text_bounds = mesh.bounds;

    if (log_item.value) {
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        log_info(format(L"[bspike] メッシュ作成 font='%ls' triangles=%zu time=%.1fms", font_name,
                        inst.text_vertices.size() / 3, ms));
    }
}

void rebuild_sphere(Instance& inst, float radius) {
    inst.sphere_radius = radius;
    inst.sphere_vertices = win::quads_to_gpu_vertices(make_uv_sphere(radius, 64, {}));
    ++inst.sphere_version;
}

win::Material material() {
    win::Material m;
    auto set_f0 = [&m](float r, float g, float b) {
        m.f0[0] = r;
        m.f0[1] = g;
        m.f0[2] = b;
    };
    // 金属の F0 はリニアの代表値 (Real-Time Rendering 4th ed. 表9.2 付近の値)
    switch (material_item.value) {
        case 0: set_f0(1.000f, 0.766f, 0.336f); m.metallic = 1.0f; break;  // 金
        case 1: set_f0(0.972f, 0.960f, 0.915f); m.metallic = 1.0f; break;  // 銀
        case 2: set_f0(0.955f, 0.638f, 0.538f); m.metallic = 1.0f; break;  // 銅
        case 3: set_f0(0.550f, 0.556f, 0.554f); m.metallic = 1.0f; break;  // クローム
        default:
            set_f0(0.04f, 0.04f, 0.04f);
            m.metallic = 0.0f;
            m.base[0] = m.base[1] = m.base[2] = 0.8f;
            break;
    }
    m.roughness = static_cast<float>(roughness_item.value);
    return m;
}

//---------------------------------------------------------------------
//	#11 本体カメラの値を調べる
//---------------------------------------------------------------------
void probe_host_camera(FILTER_PROC_VIDEO* video, Instance& inst) {
    if (!camera_log_item.value) return;
    const CAMERA_MODE mode = video->get_camera_mode ? video->get_camera_mode() : CAMERA_MODE::OFF;
    OBJECT_HANDLE camera = video->get_camera_control_object ? video->get_camera_control_object() : nullptr;
    EDIT_SECTION* edit = video->edit;
    if (!camera || !edit) {
        const std::wstring line = format(L"camera_mode=%d camera_target=%d camera_object=null", static_cast<int>(mode),
                                         video->object->is_camera_target() ? 1 : 0);
        if (line != inst.last_camera_values) {
            inst.last_camera_values = line;
            log_info(L"[bspike] #11 " + line);
        }
        return;
    }

    // エイリアス文字列は次の文字列取得で無効になるのでコピーする
    const char* alias_ptr = edit->get_object_alias ? edit->get_object_alias(camera) : nullptr;
    const std::string alias = alias_ptr ? alias_ptr : "";
    if (alias != inst.last_camera_alias) {
        inst.last_camera_alias = alias;
        log_info(L"[bspike] #11 カメラ制御のエイリアス:\n" + utf8_to_wide(alias));
    }

    // 現在のフレームでのトラックバーの値。get_effect_track_value の frame がシーン基準かオブジェクト基準か
    // SDK に書かれていないので両方で取る (scene = シーン基準、rel = カメラ制御オブジェクトの先頭基準)
    const OBJECT_LAYER_FRAME lf = edit->get_object_layer_frame ? edit->get_object_layer_frame(camera)
                                                                : OBJECT_LAYER_FRAME{-1, 0, 0};
    const double scene_frame = static_cast<double>(video->object->frame_s + video->object->frame);
    const double rel_frame = scene_frame - lf.start;
    std::wstring values = format(L"camera_mode=%d layer=%d start=%d scene_frame=%.0f :", static_cast<int>(mode), lf.layer,
                                 lf.start, scene_frame);
    for (const AliasSection& section : parse_alias(alias)) {
        const std::string_view effect_name = section.effect_name();
        if (effect_name.empty() || !edit->find_effect || !edit->get_effect_track_value) continue;
        const std::wstring weffect = utf8_to_wide(effect_name);
        EFFECT_HANDLE effect = edit->find_effect(camera, weffect.c_str());
        values += L" [" + weffect + (effect ? L"]" : L" 見つからない]");
        if (!effect) continue;
        for (const auto& [key, value] : section.items) {
            if (key == "effect.name") continue;
            const std::wstring wkey = utf8_to_wide(key);
            double v_scene = 0.0, v_rel = 0.0;
            const bool ok_scene = edit->get_effect_track_value(effect, wkey.c_str(), scene_frame, &v_scene);
            const bool ok_rel = edit->get_effect_track_value(effect, wkey.c_str(), rel_frame, &v_rel);
            if (!ok_scene && !ok_rel) continue;  // トラックバー以外の項目
            values += format(L" %ls=%.3f/%.3f", wkey.c_str(), ok_scene ? v_scene : NAN, ok_rel ? v_rel : NAN);
        }
    }
    if (values != inst.last_camera_values) {
        inst.last_camera_values = values;
        log_info(L"[bspike] #11 (値=シーン基準/カメラ先頭基準) " + values);
    }
}

//---------------------------------------------------------------------
//	描画
//---------------------------------------------------------------------
bool render(FILTER_PROC_VIDEO* video, Instance& inst) {
    const auto t0 = std::chrono::steady_clock::now();
    const int content = std::clamp(content_item.value, 0, 2);
    const bool want_text = content == 0 || content == 2;
    const bool want_sphere = content == 1 || content == 2;

    if (want_text) {
        std::wstring key = text_mesh_key();
        if (key != inst.text_key) rebuild_text(video, inst, std::move(key));
    }
    const float radius = static_cast<float>(sphere_radius_item.value);
    if (want_sphere && radius != inst.sphere_radius) rebuild_sphere(inst, radius);

    // 出力画像の大きさ: 既定はシーンと同じ (画像の中心 = オブジェクトの座標)
    const int w = out_width_item.value >= 1.0 ? static_cast<int>(out_width_item.value) : video->scene->width;
    const int h = out_height_item.value >= 1.0 ? static_cast<int>(out_height_item.value) : video->scene->height;
    if (w <= 0 || h <= 0) return false;
    video->set_image_data(nullptr, w, h);
    ID3D11Texture2D* target = video->get_image_texture2d ? video->get_image_texture2d() : nullptr;

    // 内蔵カメラ: (0,0,-視点距離) から原点を見る。z=0 の面が 1 単位 = 1 画素
    Camera cam;
    cam.focal_px = static_cast<float>(focal_item.value);
    cam.eye = {0.0f, 0.0f, -cam.focal_px};
    cam.far_z = cam.focal_px + 20000.0f;
    const Mat4 view_proj =
        perspective_px(static_cast<float>(w), static_cast<float>(h), cam.focal_px, cam.near_z, cam.far_z) *
        view_matrix(cam);
    const Mat3 rot = rotation_xyz(static_cast<float>(rx_item.value), static_cast<float>(ry_item.value),
                                  static_cast<float>(rz_item.value));

    std::vector<win::DrawItem> draw_items;
    if (want_text) draw_items.push_back({&inst.text_vertices, inst.text_version, inst.text_key_ptr(), make_transform(rot, {})});
    if (want_sphere) {
        // 文字と並べるときは文字の右に置く
        const float x = want_text ? inst.text_bounds.max.x + radius * 1.2f : 0.0f;
        draw_items.push_back(
            {&inst.sphere_vertices, inst.sphere_version, inst.sphere_key_ptr(), make_transform(rot, {x, 0.0f, 0.0f})});
    }

    win::FrameParams params;
    params.view_proj = view_proj;
    params.eye = cam.eye;
    params.material = material();
    params.exposure = static_cast<float>(exposure_item.value);
    params.env_rotation_deg = static_cast<float>(env_rotation_item.value);
    params.key_light = static_cast<float>(key_light_item.value);
    params.view_mode = std::clamp(view_item.value, 0, 2);
    params.culling = culling_item.value;
    params.tonemap = tonemap_item.value;
    params.msaa = msaa_item.value;
    params.guard = static_cast<win::StateGuard>(std::clamp(guard_item.value, 0, 1));
    params.measure_gpu = timing_item.value;

    win::RenderReport report;
    bool ok = false;
    std::wstring device_summary;
    {
        const std::lock_guard lock(g_render_mutex);
        ok = g_renderer.render(target, draw_items, params, report);
        device_summary = g_renderer.device_summary();
    }
    const double cpu_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

    if (log_item.value) {
        // #12: 画素形式・大きさ (プレビューと書き出しで変わるか)。変わったときだけ出す
        const D3D11_TEXTURE2D_DESC& d = report.target_desc;
        const std::wstring desc =
            format(L"#12 object画像 %ux%u format=%d(%ls) bind=0x%X misc=0x%X usage=%d samples=%u mips=%u | %ls", d.Width,
                   d.Height, static_cast<int>(d.Format), format_name(d.Format), d.BindFlags, d.MiscFlags,
                   static_cast<int>(d.Usage), d.SampleDesc.Count, d.MipLevels, device_summary.c_str());
        if (desc != inst.last_desc_log) {
            inst.last_desc_log = desc;
            log_info(L"[bspike] " + desc);
        }
        if (report.shader_compile_ms >= 0.0) log_info(format(L"[bspike] シェーダのコンパイル %.1fms", report.shader_compile_ms));
        // #9: 状態の退避・復元の結果。変わったときだけ出す
        const std::wstring state = format(
            L"#9 guard=%ls msaa=%d triangles=%zu render=%ls host_state=%ls%ls frame_ref=%d",
            report.guard_used == win::StateGuard::Swap ? L"Swap" : L"Manual", report.msaa_used, report.triangles,
            ok ? L"ok" : (L"FAILED: " + report.error).c_str(), report.state_unchanged ? L"unchanged" : L"CHANGED: ",
            report.state_diff.c_str(), video->scene->is_reference_frame() ? 1 : 0);
        if (state != inst.last_state_log) {
            inst.last_state_log = state;
            (ok && report.state_unchanged ? log_info : log_warn)(L"[bspike] " + state);
        }
    }

    // #13: 時間 (kTimingWindow 回ごとに平均と最大)
    if (timing_item.value) {
        ++inst.timing_count;
        inst.cpu_sum += cpu_ms;
        inst.cpu_max = std::max(inst.cpu_max, cpu_ms);
        if (report.gpu_ms >= 0.0) {
            ++inst.gpu_count;
            inst.gpu_sum += report.gpu_ms;
            inst.gpu_max = std::max(inst.gpu_max, report.gpu_ms);
        }
        if (inst.timing_count >= kTimingWindow) {
            log_info(format(L"[bspike] #13 %dx%d msaa=%d triangles=%zu: CPU(GPU待ち込み) 平均%.2fms 最大%.2fms / GPU 平均%.2fms "
                            L"最大%.2fms (%d回)",
                            w, h, report.msaa_used, report.triangles, inst.cpu_sum / inst.timing_count, inst.cpu_max,
                            inst.gpu_count ? inst.gpu_sum / inst.gpu_count : -1.0, inst.gpu_max, inst.timing_count));
            inst.timing_count = inst.gpu_count = 0;
            inst.cpu_sum = inst.cpu_max = inst.gpu_sum = inst.gpu_max = 0.0;
        }
    }
    return ok;
}

bool func_proc_video(FILTER_PROC_VIDEO* video) {
    try {
        Instance local;  // userdata が無い場合 (想定外) はキャッシュせずに描く
        Instance* inst = video->userdata ? static_cast<Instance*>(video->userdata) : &local;
        const std::lock_guard lock(inst->mutex);
        probe_host_camera(video, *inst);
        const bool ok = render(video, *inst);
        if (inst == &local) {
            const std::lock_guard render_lock(g_render_mutex);
            g_renderer.forget(local.text_key_ptr());
            g_renderer.forget(local.sphere_key_ptr());
        }
        // true を返して、本体の通常の経路 (後段のフィルタ → 標準描画) に画像を渡す (検証 #10)
        return ok;
    } catch (...) {
        log_warn(L"[bspike] func_proc_video で例外が発生しました");
        return false;
    }
}

FILTER_PLUGIN_TABLE filter_plugin_table = {
    FILTER_PLUGIN_TABLE::FLAG_VIDEO | FILTER_PLUGIN_TABLE::FLAG_INPUT | FILTER_PLUGIN_TABLE::FLAG_USERDATA,
    L"3Dテキスト B方式検証",
    L"B方式検証",
    L"text3d_bspike v0.1.0 (PhaseB1: own D3D11 rendering spike)",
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
    log_info(format(L"[bspike] InitializePlugin host_version=%lu", static_cast<unsigned long>(version)));
    return true;
}

EXTERN_C __declspec(dllexport) void UninitializePlugin() {
    const std::lock_guard lock(g_render_mutex);
    g_renderer.reset();
    g_dwrite.Reset();
}

EXTERN_C __declspec(dllexport) FILTER_PLUGIN_TABLE* GetFilterPluginTable(void) { return &filter_plugin_table; }
