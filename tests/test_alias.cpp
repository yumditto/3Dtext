#include <doctest.h>

#include <ostream>  // MSVC: doctest が string_view を文字列化するのに basic_ostream の完全な定義が要る

#include "text3d/alias.hpp"

using namespace text3d;

TEST_CASE("エイリアス: 節と key=value に分ける (CRLF・BOM・空行・'=' を含む値)") {
    const char* text =
        "\xEF\xBB\xBF[Object]\r\n"
        "layer=3\r\n"
        "\r\n"
        "[Object.0]\r\n"
        "effect.name=\xE3\x82\xAB\xE3\x83\xA1\xE3\x83\xA9\r\n"  // カメラ
        "X=12.50\r\n"
        "expr=a=b\r\n"
        "no equal line\r\n"
        "[Object.1]\n"
        "effect.name=dummy\n";
    const auto sections = parse_alias(text);
    REQUIRE(sections.size() == 3);
    CHECK(sections[0].name == "Object");
    CHECK(sections[0].find("layer") == "3");
    CHECK(sections[1].name == "Object.0");
    CHECK(sections[1].effect_name() == "\xE3\x82\xAB\xE3\x83\xA1\xE3\x83\xA9");
    CHECK(sections[1].find("X") == "12.50");
    CHECK(sections[1].find("expr") == "a=b");
    CHECK_FALSE(sections[1].find("no equal line").has_value());
    CHECK(sections[1].items.size() == 3);
    CHECK(sections[2].effect_name() == "dummy");
    CHECK(sections[0].effect_name().empty());
}

TEST_CASE("エイリアス: 節の前の行は名前が空の節に入る") {
    const auto sections = parse_alias("a=1\n[S]\nb=2");
    REQUIRE(sections.size() == 2);
    CHECK(sections[0].name.empty());
    CHECK(sections[0].find("a") == "1");
    CHECK(sections[1].find("b") == "2");
}

TEST_CASE("エイリアス: 数値の読み取り") {
    CHECK(parse_alias_number("12.5") == doctest::Approx(12.5));
    CHECK(parse_alias_number("-3") == doctest::Approx(-3.0));
    CHECK(parse_alias_number("+4.25") == doctest::Approx(4.25));
    CHECK(parse_alias_number("0.00,100.00,linear") == doctest::Approx(0.0));  // 区間の始点
    CHECK_FALSE(parse_alias_number("abc").has_value());
    CHECK_FALSE(parse_alias_number("").has_value());
    CHECK_FALSE(parse_alias_number("1.0x").has_value());
}
