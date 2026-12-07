#pragma once
// 3Dテキスト コア: 2D アウトライン (フォントの字形) と曲線の平坦化
//
// 座標は DirectWrite の GetGlyphRunOutline() と同じく、原点 = ベースライン左端、x = 右、y = 下 (px)。
// これは AviUtl2 のオブジェクト座標 (x右 / y下) とそのまま一致する。
#include <vector>

namespace text3d {

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
};

constexpr Vec2 operator+(Vec2 a, Vec2 b) { return {a.x + b.x, a.y + b.y}; }
constexpr Vec2 operator-(Vec2 a, Vec2 b) { return {a.x - b.x, a.y - b.y}; }
constexpr Vec2 operator*(Vec2 a, float s) { return {a.x * s, a.y * s}; }
constexpr Vec2 operator*(float s, Vec2 a) { return a * s; }
constexpr float dot(Vec2 a, Vec2 b) { return a.x * b.x + a.y * b.y; }
// 2D 外積 (z 成分)。y 下向きの画面では、正 = 画面上で時計回り
constexpr float cross(Vec2 a, Vec2 b) { return a.x * b.y - a.y * b.x; }
float length(Vec2 a);

// 閉じた折れ線 (最後の点から最初の点へ暗黙に閉じる。始点の重複は持たない)
using Contour = std::vector<Vec2>;

// 符号付き面積。y 下向きの画面で時計回りの輪郭が正
float signed_area(const Contour& c);

// 塗りつぶし規則 (Direct2D の D2D1_FILL_MODE に対応)
enum class FillRule {
    EvenOdd,  // D2D1_FILL_MODE_ALTERNATE
    NonZero,  // D2D1_FILL_MODE_WINDING (DirectWrite のグリフはこちら)
};

struct Outline {
    std::vector<Contour> contours;
    FillRule fill_rule = FillRule::NonZero;

    bool empty() const { return contours.empty(); }
};

// パス命令 (DirectWrite の IDWriteGeometrySink と同じ粒度) を受け取り、曲線を折れ線にして Outline を作る
//
// tolerance: 曲線と折れ線の最大のずれ (px)。小さいほど細かく分割する
// 3点未満の輪郭・連続する重複点・NaN/無限大を含む点は捨てる
class OutlineBuilder {
public:
    explicit OutlineBuilder(float tolerance);

    void move_to(Vec2 p);
    void line_to(Vec2 p);
    void quad_to(Vec2 control, Vec2 p);
    void cubic_to(Vec2 control1, Vec2 control2, Vec2 p);
    void close();
    void set_fill_rule(FillRule rule) { outline_.fill_rule = rule; }

    // 開いたままの輪郭も閉じて返す。呼んだ後のビルダーは空に戻る
    Outline finish();

private:
    void add_point(Vec2 p);

    float tolerance_;
    Outline outline_;
    Contour current_;
    Vec2 pen_{};
    bool has_pen_ = false;
};

// 曲線の分割数 (Wang の式)。最大のずれが tolerance 以下になる最小の分割数を 1〜256 に丸めて返す
int quad_segments(Vec2 p0, Vec2 control, Vec2 p1, float tolerance);
int cubic_segments(Vec2 p0, Vec2 control1, Vec2 control2, Vec2 p1, float tolerance);

}  // namespace text3d
