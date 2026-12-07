#pragma once
// 3Dテキスト コア: AviUtl2 のエイリアス文字列 (.object と同じ形式) の読み取り
//
// EDIT_SECTION::get_object_alias() が返す UTF-8 の文字列を、節 ([名前]) と key=value の組に分ける。
// 本体カメラの設定値を探す検証 (#11) で、どの項目名があるかを調べるのに使う。
//
// 形式の仮定 (SDK のコメント「オブジェクトエイリアスファイル(.object)と同じフォーマット」より):
//   - 行は LF か CRLF で区切る
//   - "[名前]" で節が始まる。節の前の行は名前が空の節に入れる
//   - "key=value" は最初の '=' で分ける。'=' の無い行と空行は無視する
//   - エフェクト名は節の中の "effect.name" の値
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace text3d {

struct AliasSection {
    std::string name;
    std::vector<std::pair<std::string, std::string>> items;  // 出てきた順

    // 同じキーが複数あれば最初の値。無ければ nullopt
    std::optional<std::string_view> find(std::string_view key) const;
    // effect.name の値 (無ければ空)
    std::string_view effect_name() const;
};

std::vector<AliasSection> parse_alias(std::string_view text);

// "12.34" のような数値を読む。トラックバーの値は "始点,終点,移動方法..." のように ',' 区切りになることがあり、
// その場合は先頭の値を読む。数値でなければ nullopt
std::optional<double> parse_alias_number(std::string_view value);

// トラックバーの値の文字列 ("12.34" や "始点,中間点…,終点,移動方法,…") の、先頭から続く数値すべてに delta を足す。
// 移動 (アニメーション) を付けたまま全体をずらすのに使う。数値は decimals 桁で書き、[min_value, max_value] に収める。
// 移動方法など数値でない項目とその後ろはそのまま残す。先頭が数値でなければ nullopt
std::optional<std::string> offset_track_value(std::string_view value, double delta, int decimals, double min_value,
                                              double max_value);

}  // namespace text3d
