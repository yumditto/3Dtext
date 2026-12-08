#pragma once
// 3Dテキスト コア: シャイン (文字の上を流れる光の帯)
//
// 文字の座標 (メッシュの x 右 / y 下、回転をかける前) で、向き dir に沿った位置 s = dot(p.xy, dir) を測り、
// 帯の中心 center からの距離で明るさを決める。帯の中では一定、ぼかしの範囲で 0 まで滑らかに落ちる。
// 明るさは HDR の光として面の色に足す (ブルームを使えば帯もにじむ)。
//   角度 0 = 縦の帯が左から右へ流れる。正の角度で帯が「/」の向きに傾く (y 下の座標で dir = (cos, sin))。
//
// B方式のシェーダ (plugin/bcommon/shaders/scene.hlsl の shine_light) はここの式を写したもの。式を変えるときは両方をそろえる。
#include <cstdint>

#include "text3d/math.hpp"
#include "text3d/mesh.hpp"
#include "text3d/outline.hpp"

namespace text3d {

struct ShineParams {
    float strength = 0.0f;   // 帯の明るさ (HDR, 1 = 白の明るさを足す)。0 ならなし
    float position = 0.5f;   // 0 = 帯が文字の手前 (左) の外、1 = 奥 (右) の外。0〜1 で文字の上を通り過ぎる
    float angle_deg = 30.0f; // 帯の傾き
    float width = 40.0f;     // 帯の幅 (px)
    float softness = 0.5f;   // 0 = くっきり、1 = 全体がぼける
    Vec3 color{1.0f, 1.0f, 1.0f};  // 帯の色 (リニア)
    // 当てる面: mesh_material_slot() の番号ごとのビット (bit i = 縁 i/4 の 面 i%4)
    std::uint32_t slot_mask = 0x3;
};

// 当てる面の選び方
enum class ShineTarget : std::uint8_t {
    TextFrontBevel = 0,     // 文字の前面とベベル
    AllFrontBevel = 1,      // 文字と縁取りの前面とベベル
    Everything = 2,         // すべての面
};
std::uint32_t shine_slot_mask(ShineTarget target);

// 帯が流れる向き (単位ベクトル、xy)
Vec2 shine_direction(float angle_deg);

// 帯の中心。bounds (文字全体の外接直方体) を向きに沿って測った範囲 [smin, smax] の外側から外側まで
float shine_center(const Bounds& bounds, const ShineParams& params);

// 位置 p (文字の座標) での帯の強さ 0〜1 (strength・色は掛けない)
float shine_profile(Vec3 p, Vec2 dir, float center, float width, float softness);

// 自動で流すときの位置: interval 秒ごとに、duration 秒かけて 0 → 1。それ以外の時間は 1 (流れ終わり)。
// time はオブジェクトの始まりからの秒、delay 秒たってから始める。interval <= 0 なら 1 回だけ
float shine_auto_position(double time, double delay, double interval, double duration);

// ---- 光走査 ----
//
// 断面: ベベルの頂点が持つ断面に沿った位置 arc (MeshVertex::bevel_arc、外周 0 → 内側 1) で測る。
//   線は輪郭に沿ってベベル全体に一度に現れ、断面の上を外周から内側へ (逆向きも可) 動く。
// 一周: 側面とベベルの頂点が持つ輪郭に沿った位置 (MeshVertex::contour_loop、一周 0 → 1) で測る。
//   光が輪郭に沿って (時計回り、逆向きも可) 回る。どの輪郭 (穴を含む) も同じ時間で一周する。
// 明るさは HDR の光として足す (シャインと同じ)。scene.hlsl の bevel_scan_light はここの式を写したもの
enum class BevelScanMode : std::uint8_t {
    Profile = 0,  // ベベルの断面に沿って (外周 ↔ 内側)
    Loop = 1,     // 輪郭に沿って一周
};

struct BevelScanParams {
    BevelScanMode mode = BevelScanMode::Profile;
    float strength = 0.0f;  // 線の明るさ (HDR)。0 ならなし
    // 断面: 0 = 線が外周の外、1 = 内側の縁の外。0〜1 でベベルの上を通り過ぎる
    // 一周: 0〜1 で一周 (0 = 輪郭の一番上の点)
    float position = 0.5f;
    // 線の幅。断面: 断面の長さに対する割合 0〜1。一周: 周の長さに対する割合 (光 1 つの間隔まで)
    float width = 0.3f;
    float softness = 0.6f;  // 0 = くっきり、1 = 全体がぼける
    bool inward = true;     // 断面: true = 外周 → 内側。一周: true = 時計回り
    int count = 1;          // 一周: 輪郭に並ぶ光の数 (1〜kMaxBevelScanCount、等間隔)
    Vec3 color{1.0f, 1.0f, 1.0f};
    // 当てる面: mesh_material_slot() の番号ごとのビット。ベベル (面 1) のビットだけが意味を持つ
    std::uint32_t slot_mask = 0x2;
};

inline constexpr int kMaxBevelScanCount = 16;

// 当てる面: ベベルだけか側面も含めるか、縁取りにも当てるか
std::uint32_t bevel_scan_slot_mask(bool include_borders, bool include_sides = false);

// 線の中心の arc の値。position 0 / 1 で線がベベルの外に出きるように幅の半分だけ外から外まで動かす。
// 内側 → 外周 のときは 1 - (外周 → 内側 の値)
float bevel_scan_center(const BevelScanParams& params);

// arc (負ならベベル以外 → 0) での線の強さ 0〜1。shine_profile と同じ形 (中は一定、ぼかしで滑らかに 0)
float bevel_scan_profile(float arc, float center, float width, float softness);

// 一周の光の中心 (0〜1、時計回りでないときは逆に進む)
float bevel_scan_loop_center(const BevelScanParams& params);
// 輪郭に沿った位置 loop (MeshVertex::kNoContourLoop に近い値なら側面・ベベル以外 → 0) での光の強さ 0〜1。
// count 個の光が等間隔に並ぶ。幅は周に対する割合で、光の間隔 (1 / count) を超えない
float bevel_scan_loop_profile(float loop, float center, float width, float softness, int count);

}  // namespace text3d
