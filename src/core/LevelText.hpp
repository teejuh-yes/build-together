#pragma once
// Helpers for GD's text formats. No game code, so these are unit tested too.

#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace together {

inline std::vector<std::string_view> split(std::string_view text, char sep) {
    std::vector<std::string_view> parts;
    size_t start = 0;
    while (true) {
        auto end = text.find(sep, start);
        parts.push_back(text.substr(start, end - start));
        if (end == std::string_view::npos) return parts;
        start = end + 1;
    }
}

using Pairs = std::vector<std::pair<std::string_view, std::string_view>>;

// Splits "a,1,b,2" into pairs. A dangling key at the end is dropped.
inline Pairs pairs(std::string_view text, char sep) {
    Pairs out;
    auto parts = split(text, sep);
    for (size_t i = 0; i + 1 < parts.size(); i += 2) out.emplace_back(parts[i], parts[i + 1]);
    return out;
}

inline double number(std::string_view text) { return std::strtod(std::string(text).c_str(), nullptr); }

struct ObjectInfo {
    std::string_view id;
    double x = 0, y = 0;
};

inline std::optional<ObjectInfo> objectInfo(std::string_view text) {
    ObjectInfo info;
    for (auto [key, value] : pairs(text, ',')) {
        if (key == "1") info.id = value;
        else if (key == "2") info.x = number(value);
        else if (key == "3") info.y = number(value);
    }
    if (info.id.empty()) return std::nullopt;
    return info;
}

// If two objects differ only in position, returns how far to move the first.
inline std::optional<std::pair<double, double>> moveBetween(std::string_view from, std::string_view to) {
    auto a = pairs(from, ','), b = pairs(to, ',');
    if (a.size() != b.size()) return std::nullopt;
    double dx = 0, dy = 0;
    for (size_t i = 0; i < a.size(); i++) {
        if (a[i].first != b[i].first) return std::nullopt;
        if (a[i].second == b[i].second) continue;
        if (a[i].first == "2") dx = number(b[i].second) - number(a[i].second);
        else if (a[i].first == "3") dy = number(b[i].second) - number(a[i].second);
        else return std::nullopt;
    }
    return std::pair{dx, dy};
}

// Settings that only matter to one person's screen: the color picker's page.
inline bool isLocalSetting(std::string_view key) { return key == "kS39"; }

// Breaks a level's settings string into one entry per setting and per color, so
// two people changing different colors do not overwrite each other.
inline std::vector<std::pair<std::string, std::string>> splitSettings(std::string_view text) {
    std::vector<std::pair<std::string, std::string>> out;
    for (auto [key, value] : pairs(text, ',')) {
        if (key.empty() || isLocalSetting(key)) continue;
        if (key != "kS38") {
            out.emplace_back("k:" + std::string(key), std::string(value));
            continue;
        }
        for (auto color : split(value, '|')) {
            for (auto [field, fieldValue] : pairs(color, '_')) {
                if (field == "6") {
                    out.emplace_back("c:" + std::string(fieldValue), std::string(color));
                    break;
                }
            }
        }
    }
    return out;
}

// The reverse of splitSettings. `state` may contain other keys too.
template <class State>
std::string joinSettings(State const& state) {
    std::string colors, rest;
    for (auto const& [key, value] : state) {
        if (key.starts_with("c:")) colors += value + "|";
        else if (key.starts_with("k:")) rest += "," + key.substr(2) + "," + value;
    }
    return "kS38," + colors + rest;
}

// Mirrors the server's checks, so one odd entry cannot get a whole batch refused.
inline bool isSendable(std::string_view key, std::string_view value) {
    if (value.size() > 1024 * 1024) return false;
    for (unsigned char c : value) if (c == ';' || c < 0x20) return false;
    auto digits = [](std::string_view s, size_t max) {
        if (s.empty() || s.size() > max) return false;
        for (char c : s) if (c < '0' || c > '9') return false;
        return true;
    };
    if (key.starts_with("k:")) {
        return key.size() > 4 && key[2] == 'k' && key[3] >= 'A' && key[3] <= 'Z' && digits(key.substr(4), 4);
    }
    if (key.starts_with("c:")) return digits(key.substr(2), 5);
    return key.starts_with("o:") || key.starts_with("m:");
}

} // namespace together
