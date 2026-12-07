//----------------------------------------------------------------------------------
//	3D編集ウィンドウの検証用プラグイン (text3d_editor_spike.aux2) フェーズB1.5
//
//	1 つの汎用プラグイン (.aux2) の中で、次の 2 つを登録する。
//	  - メディアオブジェクト「3Dテキスト 編集検証」(register_filter_plugin)。B方式で描く
//	  - ウィンドウ「3Dテキスト エディタ (検証)」(register_window_client)。選択中のオブジェクトを 3D で表示し、
//	    マウスで回した結果を call_edit_section でオブジェクトへ書き戻す
//	同じ DLL の中なので、メッシュはフィルタが作ったものをメモリで共有する (レジストリ)。
//
//	確かめること (手順は docs/phaseB1_5-editor-window.md):
//	  #14 .aux2 からメディアオブジェクトとウィンドウを同時に登録できるか
//	  #15 ウィンドウを自前の D3D11 デバイスで描けるか。本体のデバイスの性質 (マルチスレッド保護など) をログに出す
//	  #16 ウィンドウでの操作を、設定値 (トラックバー) と汎用データ項目に書き戻せるか。Undo・プレビューの更新
//	  #17 本体のイベント (選択・フレーム・オブジェクト更新・編集状態) を追いかけられるか
//	  #18 再生中・書き出し中の書き戻しの扱い
//----------------------------------------------------------------------------------
#include "aviutl2_sdk.hpp"

#include <d3d11_4.h>  // ID3D11Device3 (get_direct3d_device の戻り値)・ID3D11Multithread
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
#include <vector>

#include "../text3d/dwrite_glyph_source.hpp"
#include "d3d_renderer.hpp"
#include "gpu_text_mesh.hpp"
#include "text3d/alias.hpp"
#include "text3d/bevel.hpp"
#include "text3d/camera.hpp"

namespace {

using namespace text3d;
using text3d::win::GpuVertex;
using Microsoft::WRL::ComPtr;

constexpr wchar_t kFilterName[] = L"3Dテキスト 編集検証";
constexpr wchar_t kWindowName[] = L"3Dテキスト エディタ (検証)";
constexpr wchar_t kWindowClass[] = L"Text3DEditorSpikeWindow";
constexpr wchar_t kViewClass[] = L"Text3DEditorSpikeView";
// 書き戻す設定項目の名前 (FILTER_ITEM の名前 = エイリアスのキーと同じという仮定。#16 で確かめる)
constexpr wchar_t kItemRotX[] = L"X軸回転";
constexpr wchar_t kItemRotY[] = L"Y軸回転";
constexpr wchar_t kItemView[] = L"視点";

constexpr UINT WM_APP_EVENT = WM_APP + 1;    // wparam = EVENT_TYPE
constexpr UINT WM_APP_RENDERED = WM_APP + 2;  // フィルタが描き終えた (レジストリ更新)
constexpr int kBarHeight = 30;
constexpr int IDC_LIVE = 1001;
constexpr int IDC_STATUS = 1002;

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

//---------------------------------------------------------------------
//	フィルタとウィンドウで共有するもの
//---------------------------------------------------------------------
// 汎用データ項目「視点」の中身 (オブジェクトに保存される)
struct ViewData {
    int version = 1;
    float yaw = 0.0f;
    float pitch = 0.0f;
    float distance = 1024.0f;
};

// フィルタが最後に描いた内容。ウィンドウはこれを同じシェーダで描く
struct RenderedObject {
    std::shared_ptr<const std::vector<GpuVertex>> vertices;
    std::uint64_t version = 0;  // 全インスタンスで一意 (頂点バッファのキャッシュ判定用)
    float rx = 0.0f, ry = 0.0f, rz = 0.0f;
    ViewData view;
    win::Material material;
    int scene_width = 1920, scene_height = 1080;
    int frame = 0;
};

std::mutex g_registry_mutex;
std::map<OBJECT_HANDLE, RenderedObject> g_registry;
std::atomic<std::uint64_t> g_mesh_version{0};
HWND g_window = nullptr;
EDIT_HANDLE* g_edit = nullptr;

//---------------------------------------------------------------------
//	メディアオブジェクト「3Dテキスト 編集検証」
//---------------------------------------------------------------------
FILTER_ITEM_SELECT::ITEM material_list[] = {
    {L"金", 0}, {L"銀", 1}, {L"クローム", 2}, {L"白 (非金属)", 3}, {nullptr, 0},
};

auto text_item = FILTER_ITEM_TEXT(L"テキスト", L"大当り");
auto font_item = FILTER_ITEM_FONT(L"フォント", L"MS UI Gothic");
auto size_item = FILTER_ITEM_TRACK(L"サイズ", 200.0, 1.0, 2000.0, 0.1);
auto depth_item = FILTER_ITEM_TRACK(L"奥行き", 40.0, 0.0, 2000.0, 0.1);
auto bevel_width_item = FILTER_ITEM_TRACK(L"ベベルの幅", 6.0, 0.0, 200.0, 0.1);
auto bevel_depth_item = FILTER_ITEM_TRACK(L"ベベルの深さ", 6.0, 0.0, 1000.0, 0.1);
auto bevel_segments_item = FILTER_ITEM_TRACK(L"ベベルの段数", 4.0, 1.0, static_cast<double>(kMaxBevelSegments), 1.0);
auto rx_item = FILTER_ITEM_TRACK(kItemRotX, 0.0, -3600.0, 3600.0, 0.01);
auto ry_item = FILTER_ITEM_TRACK(kItemRotY, -20.0, -3600.0, 3600.0, 0.01);
auto rz_item = FILTER_ITEM_TRACK(L"Z軸回転", 0.0, -3600.0, 3600.0, 0.01);
auto material_item = FILTER_ITEM_SELECT(L"材質", 0, material_list);
auto roughness_item = FILTER_ITEM_TRACK(L"粗さ", 0.2, 0.0, 1.0, 0.01);
auto log_item = FILTER_ITEM_CHECK(L"ログ出力", true);
FILTER_ITEM_DATA<ViewData> view_item = {kItemView};

void* items[] = {
    &text_item,  &font_item,     &size_item,      &depth_item,     &bevel_width_item,
    &bevel_depth_item, &bevel_segments_item, &rx_item, &ry_item, &rz_item,
    &material_item, &roughness_item, &log_item,  &view_item,      nullptr,
};

std::mutex g_render_mutex;
win::Renderer g_filter_renderer;  // 本体のデバイスで描く (B方式の出力)

struct Instance {
    std::mutex mutex;
    std::wstring text_key;
    std::shared_ptr<const std::vector<GpuVertex>> vertices = std::make_shared<std::vector<GpuVertex>>();
    std::uint64_t version = 0;
    OBJECT_HANDLE handle = nullptr;
    std::wstring last_log;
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
        const std::lock_guard lock(g_registry_mutex);
        if (inst->handle) g_registry.erase(inst->handle);
    }
    {
        const std::lock_guard lock(g_render_mutex);
        g_filter_renderer.forget(inst);
    }
    delete inst;
}

win::Material material_from(int index, float roughness) {
    win::Material m;
    auto set = [&m](float r, float g, float b, float metallic) {
        m.f0[0] = r;
        m.f0[1] = g;
        m.f0[2] = b;
        m.metallic = metallic;
    };
    switch (index) {
        case 0: set(1.000f, 0.766f, 0.336f, 1.0f); break;
        case 1: set(0.972f, 0.960f, 0.915f, 1.0f); break;
        case 2: set(0.550f, 0.556f, 0.554f, 1.0f); break;
        default:
            set(0.04f, 0.04f, 0.04f, 0.0f);
            m.base[0] = m.base[1] = m.base[2] = 0.8f;
            break;
    }
    m.roughness = roughness;
    return m;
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
};

FrameCamera make_frame_camera(const ViewData& view, float width, float height) {
    Camera cam;
    cam.eye = orbit_eye({}, view.yaw, view.pitch, view.distance);
    cam.target = {};
    cam.focal_px = view.distance;
    cam.far_z = view.distance + 20000.0f;
    return {perspective_px(width, height, cam.focal_px, cam.near_z, cam.far_z) * view_matrix(cam), cam.eye};
}

win::FrameParams frame_params(const RenderedObject& r, float width, float height) {
    const FrameCamera fc = make_frame_camera(r.view, width, height);
    win::FrameParams p;
    p.view_proj = fc.view_proj;
    p.eye = fc.eye;
    p.material = r.material;
    p.msaa = 4;
    return p;
}

bool func_proc_video(FILTER_PROC_VIDEO* video) {
    try {
        Instance local;
        Instance* inst = video->userdata ? static_cast<Instance*>(video->userdata) : &local;
        const std::lock_guard lock(inst->mutex);
        inst->handle = video->object->handle;

        win::GpuTextParams tp;
        tp.text = text_item.value ? text_item.value : L"";
        tp.font = font_item.value ? font_item.value : L"";
        tp.size = static_cast<float>(size_item.value);
        tp.depth = static_cast<float>(depth_item.value);
        tp.bevel_width = static_cast<float>(bevel_width_item.value);
        tp.bevel_depth = static_cast<float>(bevel_depth_item.value);
        tp.bevel_segments = static_cast<int>(std::lround(bevel_segments_item.value));
        std::wstring key = tp.key();
        if (key != inst->text_key) {
            inst->text_key = std::move(key);
            win::GpuTextMesh mesh = win::build_gpu_text_mesh(video->edit, g_dwrite.Get(), tp);
            inst->vertices = std::make_shared<std::vector<GpuVertex>>(std::move(mesh.vertices));
            inst->version = ++g_mesh_version;
        }

        RenderedObject r;
        r.vertices = inst->vertices;
        r.version = inst->version;
        r.rx = static_cast<float>(rx_item.value);
        r.ry = static_cast<float>(ry_item.value);
        r.rz = static_cast<float>(rz_item.value);
        r.view = sanitize(view_item.value ? *view_item.value : ViewData{});
        r.material = material_from(material_item.value, static_cast<float>(roughness_item.value));
        r.scene_width = video->scene->width;
        r.scene_height = video->scene->height;
        r.frame = video->object->frame;

        const int w = video->scene->width, h = video->scene->height;
        video->set_image_data(nullptr, w, h);
        ID3D11Texture2D* target = video->get_image_texture2d ? video->get_image_texture2d() : nullptr;
        const std::vector<win::DrawItem> draw_items = {
            {r.vertices.get(), r.version, inst, make_transform(rotation_xyz(r.rx, r.ry, r.rz), {})}};
        win::RenderReport report;
        bool ok = false;
        {
            const std::lock_guard render_lock(g_render_mutex);
            ok = g_filter_renderer.render(target, draw_items, frame_params(r, static_cast<float>(w), static_cast<float>(h)),
                                          report);
            if (inst == &local) g_filter_renderer.forget(inst);
        }

        if (inst != &local) {
            const std::lock_guard reg_lock(g_registry_mutex);
            g_registry[inst->handle] = r;
        }
        if (g_window) PostMessageW(g_window, WM_APP_RENDERED, 0, reinterpret_cast<LPARAM>(inst->handle));

        if (log_item.value) {
            // #15: 本体のデバイス (フィルタの object 画像) と、EDIT_HANDLE::get_direct3d_device() が同じか
            ComPtr<ID3D11Device> device;
            if (target) target->GetDevice(&device);
            ID3D11Device3* host_device = g_edit && g_edit->get_direct3d_device ? g_edit->get_direct3d_device() : nullptr;
            const std::wstring line =
                format(L"[editor] filter render=%ls %ls object=%p view=(yaw %.1f, pitch %.1f, dist %.0f) rot=(%.1f,%.1f) "
                       L"filter_device=%p host_device=%p same=%d",
                       ok ? L"ok" : L"FAILED", report.error.c_str(), video->object->handle,
                       static_cast<double>(r.view.yaw), static_cast<double>(r.view.pitch),
                       static_cast<double>(r.view.distance), static_cast<double>(r.rx), static_cast<double>(r.ry),
                       static_cast<void*>(device.Get()), static_cast<void*>(host_device),
                       device && host_device && static_cast<void*>(device.Get()) == static_cast<void*>(host_device) ? 1
                                                                                                                   : 0);
            if (line != inst->last_log) {
                inst->last_log = line;
                log_info(line);
            }
        }
        return ok;
    } catch (...) {
        log_warn(L"[editor] func_proc_video で例外が発生しました");
        return false;
    }
}

FILTER_PLUGIN_TABLE filter_plugin_table = {
    FILTER_PLUGIN_TABLE::FLAG_VIDEO | FILTER_PLUGIN_TABLE::FLAG_INPUT | FILTER_PLUGIN_TABLE::FLAG_USERDATA,
    kFilterName,
    L"編集検証",
    L"text3d_editor_spike v0.1.0 (PhaseB1.5: editor window spike)",
    items,
    func_proc_video,
    nullptr,
    func_create,
    func_destroy,
};

//---------------------------------------------------------------------
//	ウィンドウ「3Dテキスト エディタ (検証)」
//---------------------------------------------------------------------
struct EditorState {
    HWND window = nullptr;
    HWND view = nullptr;
    HWND live_check = nullptr;
    HWND status = nullptr;

    // 自前のデバイス (#15: 本体のデバイスは本体の描画スレッドと同時に使うと安全か分からないため使わない)
    ComPtr<ID3D11Device> device;
    ComPtr<IDXGISwapChain1> swap_chain;
    win::Renderer renderer;
    std::wstring device_error;

    OBJECT_HANDLE focus = nullptr;  // 選択中のオブジェクト
    bool focus_is_ours = false;     // 「3Dテキスト 編集検証」を持っているか
    int edit_state = EDIT_HANDLE::EDIT_STATE_EDIT;

    // ドラッグ中の上書き
    enum class Drag { None, Rotate, Orbit } drag = Drag::None;
    POINT drag_start{};
    RenderedObject drag_base;  // ドラッグ開始時の値
    RenderedObject live;       // 表示中の値 (ドラッグ中はこちらを描く)
    bool has_live = false;
    std::chrono::steady_clock::time_point last_live_commit{};

    std::wstring last_commit;
    std::string last_alias;
    int events[8] = {};  // EVENT_TYPE ごとの受信回数
    bool initialized = false;
};
EditorState g_ed;

void set_status() {
    if (!g_ed.status) return;
    const wchar_t* state = g_ed.edit_state == EDIT_HANDLE::EDIT_STATE_PLAY   ? L"再生中"
                           : g_ed.edit_state == EDIT_HANDLE::EDIT_STATE_SAVE ? L"出力中"
                                                                             : L"編集中";
    std::wstring s = g_ed.focus ? (g_ed.focus_is_ours ? L"選択: 3Dテキスト 編集検証" : L"選択: 対象外のオブジェクト")
                                : L"オブジェクト未選択";
    s += format(L" | %ls | イベント 更新%d フレーム%d 選択%d 状態%d", state, g_ed.events[1], g_ed.events[2],
                g_ed.events[4], g_ed.events[5]);
    if (!g_ed.last_commit.empty()) s += L" | " + g_ed.last_commit;
    if (!g_ed.device_error.empty()) s += L" | " + g_ed.device_error;
    SetWindowTextW(g_ed.status, s.c_str());
}

void log_host_device_once() {
    static bool done = false;
    if (done || !g_edit || !g_edit->get_direct3d_device) return;
    done = true;
    ID3D11Device3* host = g_edit->get_direct3d_device();
    if (!host) {
        log_info(L"[editor] #15 get_direct3d_device() = null");
        return;
    }
    ComPtr<ID3D11Multithread> mt;
    int protected_flag = -1;
    if (SUCCEEDED(host->QueryInterface(IID_PPV_ARGS(&mt)))) protected_flag = mt->GetMultithreadProtected() ? 1 : 0;
    log_info(format(L"[editor] #15 本体デバイス=%p feature_level=0x%X creation_flags=0x%X multithread_protected=%d",
                    static_cast<void*>(host), static_cast<unsigned>(host->GetFeatureLevel()), host->GetCreationFlags(),
                    protected_flag));
}

bool ensure_view_device() {
    if (g_ed.swap_chain) return true;
    if (!g_ed.device_error.empty()) return false;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                                   static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION, &g_ed.device, nullptr, nullptr);
    if (FAILED(hr)) {
        g_ed.device_error = format(L"D3D11CreateDevice 失敗 hr=0x%08lX", static_cast<unsigned long>(hr));
        log_warn(L"[editor] " + g_ed.device_error);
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
        log_warn(L"[editor] " + g_ed.device_error);
        g_ed.device.Reset();
        return false;
    }
    log_info(format(L"[editor] #15 ウィンドウ用の自前デバイス=%p feature_level=0x%X", static_cast<void*>(g_ed.device.Get()),
                    static_cast<unsigned>(g_ed.device->GetFeatureLevel())));
    return true;
}

// 表示する値: ドラッグ中は手元の値、それ以外はフィルタが最後に描いた値
bool current_object(RenderedObject& out) {
    if (g_ed.has_live) {
        out = g_ed.live;
        return true;
    }
    if (!g_ed.focus || !g_ed.focus_is_ours) return false;
    const std::lock_guard lock(g_registry_mutex);
    const auto it = g_registry.find(g_ed.focus);
    if (it == g_registry.end()) return false;
    out = it->second;
    return true;
}

void refresh_focus();

void render_view() {
    if (!g_ed.initialized) {
        // WM_SHOWWINDOW が来ない表示のされ方でも、最初の描画で一度だけ調べる
        g_ed.initialized = true;
        log_host_device_once();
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
    if (current_object(r) && r.vertices) {
        draw_items.push_back({r.vertices.get(), r.version, &g_ed, make_transform(rotation_xyz(r.rx, r.ry, r.rz), {})});
    }
    // 出力 (シーンの大きさ) と同じ写り方になるよう、ウィンドウの高さに合わせて焦点距離を縮める
    win::FrameParams params = frame_params(r, static_cast<float>(w), static_cast<float>(h));
    if (r.scene_height > 0) {
        const float scale = static_cast<float>(h) / static_cast<float>(r.scene_height);
        const FrameCamera fc = make_frame_camera(r.view, static_cast<float>(w) / scale, static_cast<float>(h) / scale);
        params.view_proj = fc.view_proj;
    }
    params.guard = win::StateGuard::Manual;  // 自前のデバイスなので退避は不要だが、軽い方で
    win::RenderReport report;
    g_ed.renderer.render(back.Get(), draw_items, params, report);
    back.Reset();
    g_ed.swap_chain->Present(1, 0);
}

// call_edit_section で書き戻す (#16)。live: ドラッグ中の途中経過
void commit(const RenderedObject& r, bool live) {
    if (!g_edit || !g_ed.focus) return;
    struct Param {
        OBJECT_HANDLE object = nullptr;
        RenderedObject r;
        bool ok_effect = false, ok_rx = false, ok_ry = false, ok_view = false;
        std::string alias;
    } p;
    p.object = g_ed.focus;
    p.r = r;
    const auto t0 = std::chrono::steady_clock::now();
    const bool called = g_edit->call_edit_section_param(&p, [](void* param, EDIT_SECTION* edit) {
        auto& q = *static_cast<Param*>(param);
        EFFECT_HANDLE effect = edit->find_effect ? edit->find_effect(q.object, kFilterName) : nullptr;
        q.ok_effect = effect != nullptr;
        if (!effect) {
            if (edit->get_object_alias) {
                const char* a = edit->get_object_alias(q.object);
                q.alias = a ? a : "";
            }
            return;
        }
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.2f", static_cast<double>(q.r.rx));
        q.ok_rx = edit->set_effect_item_value(effect, kItemRotX, buf);
        std::snprintf(buf, sizeof(buf), "%.2f", static_cast<double>(q.r.ry));
        q.ok_ry = edit->set_effect_item_value(effect, kItemRotY, buf);
        ViewData v = q.r.view;
        q.ok_view = edit->set_effect_data_value(effect, kItemView, &v, static_cast<int>(sizeof(v)));
    });
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    g_ed.last_commit = format(L"書き戻し%ls: %ls (%.1fms)", live ? L"(途中)" : L"",
                              !called ? L"call_edit_section 失敗 (再生・出力・ドラッグ中?)"
                              : !p.ok_effect ? L"エフェクトが見つからない"
                              : (p.ok_rx && p.ok_ry && p.ok_view) ? L"ok"
                                                                  : L"一部失敗",
                              ms);
    log_info(format(L"[editor] #16 commit live=%d called=%d effect=%d rx=%d ry=%d view=%d time=%.1fms value=(rx %.2f, ry %.2f, "
                    L"yaw %.1f, pitch %.1f, dist %.0f)",
                    live ? 1 : 0, called ? 1 : 0, p.ok_effect ? 1 : 0, p.ok_rx ? 1 : 0, p.ok_ry ? 1 : 0, p.ok_view ? 1 : 0,
                    ms, static_cast<double>(r.rx), static_cast<double>(r.ry), static_cast<double>(r.view.yaw),
                    static_cast<double>(r.view.pitch), static_cast<double>(r.view.distance)));
    if (!p.alias.empty() && p.alias != g_ed.last_alias) {
        g_ed.last_alias = p.alias;
        log_info(L"[editor] #16 エフェクトが見つからないオブジェクトのエイリアス:\n" + utf8_to_wide(p.alias));
    }
    set_status();
}

// 選択中のオブジェクトを調べ直す (#17)
void refresh_focus() {
    if (!g_edit || !g_edit->call_read_section_param) return;
    struct Param {
        OBJECT_HANDLE focus = nullptr;
        bool ours = false;
        std::string alias;
    } p;
    g_edit->call_read_section_param(&p, [](void* param, EDIT_SECTION* edit) {
        auto& q = *static_cast<Param*>(param);
        q.focus = edit->get_focus_object ? edit->get_focus_object() : nullptr;
        if (!q.focus) return;
        q.ours = edit->find_effect && edit->find_effect(q.focus, kFilterName) != nullptr;
        if (q.ours && edit->get_object_alias) {
            const char* a = edit->get_object_alias(q.focus);
            q.alias = a ? a : "";
        }
    });
    if (p.focus != g_ed.focus || p.ours != g_ed.focus_is_ours) {
        log_info(format(L"[editor] #17 選択 object=%p ours=%d", p.focus, p.ours ? 1 : 0));
    }
    g_ed.focus = p.focus;
    g_ed.focus_is_ours = p.ours;
    if (!p.alias.empty() && p.alias != g_ed.last_alias) {
        // 書き戻す項目名 (エイリアスのキー) と汎用データ項目の保存形式を確かめるため
        g_ed.last_alias = p.alias;
        log_info(L"[editor] #16 選択中のオブジェクトのエイリアス:\n" + utf8_to_wide(p.alias));
    }
    if (g_edit->get_edit_state) g_ed.edit_state = g_edit->get_edit_state();
    set_status();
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
        commit(g_ed.live, true);
    }
}

void end_drag() {
    if (g_ed.drag == EditorState::Drag::None) return;
    g_ed.drag = EditorState::Drag::None;
    ReleaseCapture();
    commit(g_ed.live, false);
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
            commit(r, false);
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
            g_ed.status = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP, 152, 7, 2000, 18, hwnd,
                                          reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_STATUS)), inst, nullptr);
            const HFONT font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
            SendMessageW(g_ed.live_check, WM_SETFONT, reinterpret_cast<WPARAM>(font), FALSE);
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
            if (wparam) {
                log_host_device_once();
                refresh_focus();
            }
            break;
        case WM_APP_EVENT: {
            const int type = static_cast<int>(wparam);
            if (type >= 0 && type < static_cast<int>(std::size(g_ed.events))) ++g_ed.events[type];
            if (type == static_cast<int>(EVENT_TYPE::CHANGE_FOCUS_OBJECT) ||
                type == static_cast<int>(EVENT_TYPE::CHANGE_EDIT_STATE) ||
                type == static_cast<int>(EVENT_TYPE::UPDATE_OBJECT)) {
                refresh_focus();
            } else {
                set_status();
            }
            return 0;
        }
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
    L"3Dテキスト 編集ウィンドウ検証",
    L"text3d_editor_spike v0.1.0 (PhaseB1.5)",
};

EXTERN_C __declspec(dllexport) void InitializeLogger(LOG_HANDLE* logger) { g_logger = logger; }

EXTERN_C __declspec(dllexport) bool InitializePlugin(DWORD version) {
    g_dwrite = text3d::win::create_dwrite_factory();
    log_info(format(L"[editor] InitializePlugin host_version=%lu", static_cast<unsigned long>(version)));
    return true;
}

EXTERN_C __declspec(dllexport) void UninitializePlugin() {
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
    // #14: 汎用プラグインからメディアオブジェクトを登録する
    host->register_filter_plugin(&filter_plugin_table);
    g_edit = host->create_edit_handle();
    create_window(host);
    // #17: イベント (param に種別を入れて渡す)
    if (host->register_event_listener) {
        for (EVENT_TYPE t : {EVENT_TYPE::UPDATE_OBJECT, EVENT_TYPE::CHANGE_EDIT_FRAME, EVENT_TYPE::CHANGE_FOCUS_OBJECT,
                             EVENT_TYPE::CHANGE_EDIT_STATE}) {
            host->register_event_listener(t, reinterpret_cast<void*>(static_cast<INT_PTR>(t)), on_event);
        }
    }
    log_info(format(L"[editor] #14 RegisterPlugin: filter=登録 window=%ls edit_handle=%ls", g_window ? L"作成" : L"失敗",
                    g_edit ? L"ok" : L"null"));
}
