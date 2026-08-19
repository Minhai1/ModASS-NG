#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace modass {

struct Color {
    std::uint8_t r = 255;
    std::uint8_t g = 255;
    std::uint8_t b = 255;
    std::uint8_t opacity = 255;

    friend bool operator==(const Color&, const Color&) = default;
};

std::optional<Color> parse_ass_color(std::string_view value);
std::optional<std::uint8_t> parse_ass_opacity(std::string_view value);
std::string to_rgb_hex(Color color);
Color interpolate(Color a, Color b, double amount);

}  // namespace modass
