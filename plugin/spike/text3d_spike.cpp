//----------------------------------------------------------------------------------
//	3Dテキスト フェーズ0 検証用メディアオブジェクト (text3d_spike.auf2)
//
//	目的: 本体の draw_poly() で描いたポリゴンについて次を確かめる (docs/phase0-spike.md)
//	  1. 深度テストが効くか (描画順に関係なく手前の面が前に出るか)
//	  2. カメラ制御下で透視投影・カメラ連動するか
//	  3. 本体の光源が法線付き頂点 (VERTEX_COLOR_NORM) に当たるか
//	  4. func_proc_video() が並列に呼ばれるか (ログでスレッドIDと同時実行を記録)
//
//	シーンの生成は text3d_core (spike_scene.hpp) に置き、ここでは SDK への受け渡しだけを行う。
//----------------------------------------------------------------------------------
#include "aviutl2_sdk.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <iterator>
#include <mutex>
#include <string>
#include <vector>

#include "text3d/shading.hpp"
#include "text3d/spike_scene.hpp"

namespace {

using namespace text3d;

//---------------------------------------------------------------------
//	設定項目
//---------------------------------------------------------------------
enum Scene : int {
    kSceneOverlap = 0,
    kSceneCrossed = 1,
    kSceneCube = 2,
    kSceneLighting = 3,
};
FILTER_ITEM_SELECT::ITEM scene_list[] = {
    {L"1 重なる2枚 (深度)", kSceneOverlap},
    {L"2 交差する2枚 (深度)", kSceneCrossed},
    {L"3 立方体 (透視・カメラ)", kSceneCube},
    {L"4 球3個 (ライティング)", kSceneLighting},
    {nullptr, 0},
};
enum VertexMode : int {
    kVertexColor = 0,
    kVertexColorNorm = 1,
};
FILTER_ITEM_SELECT::ITEM vertex_list[] = {
    {L"色のみ (VERTEX_COLOR)", kVertexColor},
    {L"色+法線 (VERTEX_COLOR_NORM)", kVertexColorNorm},
    {nullptr, 0},
};

auto scene_item = FILTER_ITEM_SELECT(L"検証シーン", kSceneOverlap, scene_list);
auto size_item = FILTER_ITEM_TRACK(L"サイズ", 200.0, 10.0, 2000.0, 1.0);
auto gap_item = FILTER_ITEM_TRACK(L"奥行き差", 100.0, 0.0, 2000.0, 1.0);
auto reverse_item = FILTER_ITEM_CHECK(L"描画順を逆にする", false);
auto separator_rotation = FILTER_ITEM_SEPARATOR(L"自前の回転 (頂点座標を直接回す)");
auto rot_x_item = FILTER_ITEM_TRACK(L"頂点回転X", 0.0, -3600.0, 3600.0, 0.1);
auto rot_y_item = FILTER_ITEM_TRACK(L"頂点回転Y", 0.0, -3600.0, 3600.0, 0.1);
auto rot_z_item = FILTER_ITEM_TRACK(L"頂点回転Z", 0.0, -3600.0, 3600.0, 0.1);
auto separator_render = FILTER_ITEM_SEPARATOR(L"描画設定");
auto vertex_item = FILTER_ITEM_SELECT(L"頂点形式", kVertexColor, vertex_list);
auto culling_item = FILTER_ITEM_CHECK(L"裏面カリング", false);
auto shine_item = FILTER_ITEM_TRACK(L"光沢度", 0.5, 0.0, 1.0, 0.01);
auto log_item = FILTER_ITEM_CHECK(L"ログ出力", true);

void* items[] = {
    &scene_item,
    &size_item,
    &gap_item,
    &reverse_item,
    &separator_rotation,
    &rot_x_item,
    &rot_y_item,
    &rot_z_item,
    &separator_render,
    &vertex_item,
    &culling_item,
    &shine_item,
    &log_item,
    nullptr,
};

//---------------------------------------------------------------------
//	ログ
//---------------------------------------------------------------------
LOG_HANDLE* g_logger = nullptr;
std::atomic<int> g_in_flight{0};
std::mutex g_log_mutex;
std::wstring g_last_log_key;

void log_info(const std::wstring& message) {
    if (g_logger && g_logger->info) g_logger->info(g_logger, message.c_str());
}
void log_warn(const std::wstring& message) {
    if (g_logger && g_logger->warn) g_logger->warn(g_logger, message.c_str());
}

// 状態が変わったときだけログを出す (毎フレーム出すとログが埋まるため)
void log_state(FILTER_PROC_VIDEO* video, bool draw_ok, int concurrent) {
    const int camera_mode = video->get_camera_mode ? static_cast<int>(video->get_camera_mode()) : -1;
    wchar_t key[512];
    std::swprintf(key, std::size(key),
                  L"effect=%lld thread=%lu camera_mode=%d camera_target=%d scene=%d vertex=%d culling=%d draw_poly=%ls",
                  static_cast<long long>(video->object->effect_id), static_cast<unsigned long>(GetCurrentThreadId()),
                  camera_mode, video->object->is_camera_target() ? 1 : 0, scene_item.value, vertex_item.value,
                  culling_item.value ? 1 : 0, draw_ok ? L"ok" : L"FAILED");
    {
        std::lock_guard lock(g_log_mutex);
        if (g_last_log_key == key) return;
        g_last_log_key = key;
    }
    log_info(std::wstring(L"[text3d_spike] frame=") + std::to_wstring(video->object->frame) + L" " + key);
    if (concurrent > 1) {
        log_warn(L"[text3d_spike] func_proc_video の同時実行を検出: " + std::to_wstring(concurrent));
    }
}

//---------------------------------------------------------------------
//	描画
//---------------------------------------------------------------------
bool draw_quads(FILTER_PROC_VIDEO* video, const QuadList& quads, VertexMode mode) {
    if (quads.empty()) return true;
    const int count = static_cast<int>(quads.size());
    if (mode == kVertexColorNorm) {
        std::vector<VERTEX_COLOR_NORM> v;
        v.reserve(quads.size());
        for (const auto& q : quads) {
            v.push_back({q.pos.x, q.pos.y, q.pos.z, q.color.r, q.color.g, q.color.b, q.color.a, q.normal.x,
                         q.normal.y, q.normal.z});
        }
        return video->draw_poly(VERTEX_TYPE::QUAD_COLOR_NORM, v.data(), count, nullptr);
    }
    std::vector<VERTEX_COLOR> v;
    v.reserve(quads.size());
    for (const auto& q : quads) {
        v.push_back({q.pos.x, q.pos.y, q.pos.z, q.color.r, q.color.g, q.color.b, q.color.a});
    }
    return video->draw_poly(VERTEX_TYPE::QUAD_COLOR, v.data(), count, nullptr);
}

// 4頂点単位で並びを逆にする (四角形の中の頂点順は保つ)
QuadList reverse_quad_order(const QuadList& q) {
    QuadList r;
    r.reserve(q.size());
    for (size_t i = q.size() / 4; i-- > 0;) {
        const auto first = q.begin() + static_cast<std::ptrdiff_t>(i * 4);
        r.insert(r.end(), first, first + 4);
    }
    return r;
}

// シーン 1〜3: 四角形リストを1回の draw_poly で描く
bool draw_depth_scene(FILTER_PROC_VIDEO* video, const Mat3& rot, float size, Bounds& bounds) {
    QuadList q;
    if (scene_item.value == kSceneCrossed) {
        q = spike::make_crossed_quads(size);
    } else if (scene_item.value == kSceneCube) {
        q = spike::make_cube(size);
    } else {
        q = spike::make_overlapping_quads(size, static_cast<float>(gap_item.value), true);
    }
    if (reverse_item.value) q = reverse_quad_order(q);
    rotate(q, rot);
    bounds = compute_bounds(q);
    return draw_quads(video, q, static_cast<VertexMode>(vertex_item.value));
}

// シーン 4: 左から 色のみ / 色+法線 / 自前で陰影を焼き込んだ色のみ (焼き込みの光は左上手前から)
// ※このシーンでは「頂点形式」の設定は使わない
bool draw_lighting_scene(FILTER_PROC_VIDEO* video, const Mat3& rot, float size, Bounds& bounds) {
    const float radius = size * 0.5f;
    QuadList plain = make_uv_sphere(radius, 24, spike::kWhite);
    rotate(plain, rot);
    QuadList with_normal = plain;
    QuadList baked = plain;
    bake_lambert(baked, Vec3{1.0f, 1.0f, 1.0f}, 0.25f);

    const float step = radius * 2.4f;
    translate(plain, {-step, 0, 0});
    translate(baked, {step, 0, 0});
    bool ok = draw_quads(video, plain, kVertexColor);
    ok = draw_quads(video, with_normal, kVertexColorNorm) && ok;
    ok = draw_quads(video, baked, kVertexColor) && ok;
    bounds = {{-step - radius, -radius, -radius}, {step + radius, radius, radius}};
    return ok;
}

struct InFlightGuard {
    int count;
    InFlightGuard() : count(++g_in_flight) {}
    ~InFlightGuard() { --g_in_flight; }
    InFlightGuard(const InFlightGuard&) = delete;
    InFlightGuard& operator=(const InFlightGuard&) = delete;
};

bool func_proc_video(FILTER_PROC_VIDEO* video) {
    const InFlightGuard in_flight;
    try {
        const float size = static_cast<float>(size_item.value);
        const Mat3 rot = rotation_xyz(static_cast<float>(rot_x_item.value), static_cast<float>(rot_y_item.value),
                                      static_cast<float>(rot_z_item.value));

        // 本体側の描画状態は毎回明示的に設定する (既定値に依存しない)
        video->set_culling_state(culling_item.value);
        video->set_material_shine(static_cast<float>(shine_item.value));

        Bounds bounds{};
        const bool ok = scene_item.value == kSceneLighting ? draw_lighting_scene(video, rot, size, bounds)
                                                           : draw_depth_scene(video, rot, size, bounds);

        // 自前描画なのでアンカー枠を自分で設定する (SDK サンプル case 1 と同じ)
        const float extent_x = std::max(std::abs(bounds.min.x), std::abs(bounds.max.x)) * 2.0f;
        const float extent_y = std::max(std::abs(bounds.min.y), std::abs(bounds.max.y)) * 2.0f;
        video->set_default_anchor(static_cast<int>(std::ceil(extent_x)), static_cast<int>(std::ceil(extent_y)));

        if (log_item.value) log_state(video, ok, in_flight.count);
    } catch (...) {
        // C の境界を例外で越えない
        log_warn(L"[text3d_spike] func_proc_video で例外が発生しました");
    }
    return false;  // 以降の処理 (標準描画) を中断する
}

FILTER_PLUGIN_TABLE filter_plugin_table = {
    FILTER_PLUGIN_TABLE::FLAG_VIDEO | FILTER_PLUGIN_TABLE::FLAG_INPUT,
    L"3Dテキスト検証 (Phase0)",
    L"3Dテキスト検証",
    L"text3d draw_poly spike v0.0.1",
    items,
    func_proc_video,
    nullptr,  // func_proc_audio
    nullptr,  // func_create
    nullptr,  // func_destroy
};

}  // namespace

//---------------------------------------------------------------------
//	公開関数
//---------------------------------------------------------------------
EXTERN_C __declspec(dllexport) void InitializeLogger(LOG_HANDLE* logger) { g_logger = logger; }

EXTERN_C __declspec(dllexport) bool InitializePlugin(DWORD version) {
    log_info(L"[text3d_spike] InitializePlugin host_version=" + std::to_wstring(version));
    return true;
}

EXTERN_C __declspec(dllexport) void UninitializePlugin() {}

EXTERN_C __declspec(dllexport) FILTER_PLUGIN_TABLE* GetFilterPluginTable(void) { return &filter_plugin_table; }
