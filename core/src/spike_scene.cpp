#include "text3d/spike_scene.hpp"

namespace text3d::spike {

QuadList make_overlapping_quads(float size, float gap, bool near_first) {
    const float d = size * 0.25f;
    const QuadList near_quad = make_quad({-d, -d, -gap * 0.5f}, size, size, Mat3{}, kRed);
    const QuadList far_quad = make_quad({d, d, gap * 0.5f}, size, size, Mat3{}, kBlue);
    QuadList q;
    append(q, near_first ? near_quad : far_quad);
    append(q, near_first ? far_quad : near_quad);
    return q;
}

QuadList make_crossed_quads(float size) {
    QuadList q = make_quad({0, 0, 0}, size, size, Mat3{}, kRed);
    append(q, make_quad({0, 0, 0}, size, size, rotation_y(45.0f), kGreen));
    return q;
}

QuadList make_cube(float size) {
    struct Face {
        Mat3 orientation;
        ColorRGBA color;
    };
    // make_quad の基準面は -z 向き。各面の外向き法線になるよう回す
    const Face faces[] = {
        {Mat3{}, kRed},                   // 手前 (-z)
        {rotation_y(-90.0f), kGreen},     // 右 (+x)
        {rotation_x(-90.0f), kBlue},      // 上 (-y)
        {rotation_y(90.0f), kMagenta},    // 左 (-x)
        {rotation_x(90.0f), kYellow},     // 下 (+y)
        {rotation_y(180.0f), kCyan},      // 奥 (+z)
    };
    QuadList q;
    for (const auto& f : faces) {
        const Vec3 center = (f.orientation * Vec3{0, 0, -1}) * (size * 0.5f);
        append(q, make_quad(center, size, size, f.orientation, f.color));
    }
    return q;
}

}  // namespace text3d::spike
