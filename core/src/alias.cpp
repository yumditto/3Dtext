#include "text3d/alias.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <system_error>

namespace text3d {

namespace {

std::string_view trim(std::string_view s) {
    const auto is_space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!s.empty() && is_space(s.front())) s.remove_prefix(1);
    while (!s.empty() && is_space(s.back())) s.remove_suffix(1);
    return s;
}

}  // namespace

std::optional<std::string_view> AliasSection::find(std::string_view key) const {
    for (const auto& [k, v] : items) {
        if (k == key) return std::string_view(v);
    }
    return std::nullopt;
}

std::string_view AliasSection::effect_name() const { return find("effect.name").value_or(std::string_view{}); }

std::vector<AliasSection> parse_alias(std::string_view text) {
    // UTF-8 の BOM は読み飛ばす
    if (text.size() >= 3 && text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3);

    std::vector<AliasSection> sections;
    while (!text.empty()) {
        const size_t eol = text.find('\n');
        std::string_view line = trim(text.substr(0, eol));
        text = eol == std::string_view::npos ? std::string_view{} : text.substr(eol + 1);
        if (line.empty()) continue;

        if (line.front() == '[' && line.back() == ']') {
            sections.push_back({std::string(line.substr(1, line.size() - 2)), {}});
            continue;
        }
        const size_t eq = line.find('=');
        if (eq == std::string_view::npos) continue;
        if (sections.empty()) sections.push_back({});
        sections.back().items.emplace_back(std::string(trim(line.substr(0, eq))), std::string(trim(line.substr(eq + 1))));
    }
    return sections;
}

std::optional<double> parse_alias_number(std::string_view value) {
    value = trim(value.substr(0, value.find(',')));
    if (value.empty()) return std::nullopt;
    if (value.front() == '+') value.remove_prefix(1);
    double out = 0.0;
    const auto [ptr, ec] = std::from_chars(value.data(), value.data() + value.size(), out);
    if (ec != std::errc{} || ptr != value.data() + value.size()) return std::nullopt;
    return out;
}

std::optional<std::string> offset_track_value(std::string_view value, double delta, int decimals, double min_value,
                                              double max_value) {
    std::string out;
    std::size_t numbers = 0;
    bool in_numbers = true;
    std::size_t pos = 0;
    while (pos <= value.size()) {
        const std::size_t comma = value.find(',', pos);
        const std::string_view token = value.substr(pos, comma == std::string_view::npos ? std::string_view::npos : comma - pos);
        if (numbers > 0) out += ',';
        std::optional<double> number = in_numbers ? parse_alias_number(token) : std::nullopt;
        if (number && std::isfinite(*number)) {
            const double v = std::clamp(*number + delta, min_value, max_value);
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.*f", std::clamp(decimals, 0, 6), v);
            out += buf;
        } else {
            in_numbers = false;
            out += token;
        }
        ++numbers;
        if (comma == std::string_view::npos) break;
        pos = comma + 1;
    }
    // 先頭が数値でなければ変えない
    if (!parse_alias_number(value.substr(0, value.find(',')))) return std::nullopt;
    return out;
}

}  // namespace text3d
