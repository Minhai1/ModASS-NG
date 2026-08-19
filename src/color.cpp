#include "modass/color.hpp"
#include "modass/material.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace modass {
namespace {

std::string_view trim(std::string_view value) {
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
        value.remove_prefix(1);
    }
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) {
        value.remove_suffix(1);
    }
    return value;
}

std::optional<std::uint32_t> parse_ass_hex(std::string_view value) {
    value = trim(value);
    if (!value.empty() && value.back() == '&') {
        value.remove_suffix(1);
    }
    if (value.size() >= 2 && value[0] == '&' && (value[1] == 'H' || value[1] == 'h')) {
        value.remove_prefix(2);
    } else if (!value.empty() && (value[0] == 'H' || value[0] == 'h')) {
        value.remove_prefix(1);
    }
    if (value.empty() || value.size() > 8) {
        return std::nullopt;
    }
    std::uint32_t result = 0;
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result, 16);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
        return std::nullopt;
    }
    return result;
}

std::uint8_t lerp_channel(std::uint8_t a, std::uint8_t b, double amount) {
    const auto value = std::lround(static_cast<double>(a) +
                                   (static_cast<double>(b) - static_cast<double>(a)) * amount);
    return static_cast<std::uint8_t>(std::clamp<long>(value, 0, 255));
}

}  // namespace

std::optional<Color> parse_ass_color(std::string_view value) {
    const auto raw = parse_ass_hex(value);
    if (!raw) {
        return std::nullopt;
    }
    const std::uint8_t transparency = static_cast<std::uint8_t>((*raw >> 24) & 0xffU);
    return Color{
        static_cast<std::uint8_t>(*raw & 0xffU),
        static_cast<std::uint8_t>((*raw >> 8) & 0xffU),
        static_cast<std::uint8_t>((*raw >> 16) & 0xffU),
        static_cast<std::uint8_t>(255U - transparency),
    };
}

std::optional<std::uint8_t> parse_ass_opacity(std::string_view value) {
    const auto raw = parse_ass_hex(value);
    if (!raw || *raw > 255U) {
        return std::nullopt;
    }
    return static_cast<std::uint8_t>(255U - *raw);
}

std::string to_rgb_hex(Color color) {
    std::ostringstream stream;
    stream << '#' << std::uppercase << std::hex << std::setfill('0')
           << std::setw(2) << static_cast<int>(color.r)
           << std::setw(2) << static_cast<int>(color.g)
           << std::setw(2) << static_cast<int>(color.b);
    return stream.str();
}

Color interpolate(Color a, Color b, double amount) {
    amount = std::clamp(amount, 0.0, 1.0);
    return Color{
        lerp_channel(a.r, b.r, amount),
        lerp_channel(a.g, b.g, amount),
        lerp_channel(a.b, b.b, amount),
        lerp_channel(a.opacity, b.opacity, amount),
    };
}

Color Material::sample(double u, double v) const {
    u = std::clamp(u, 0.0, 1.0);
    v = std::clamp(v, 0.0, 1.0);
    const Color top = interpolate(corners[0], corners[1], u);
    const Color bottom = interpolate(corners[2], corners[3], u);
    return interpolate(top, bottom, v);
}

}  // namespace modass
