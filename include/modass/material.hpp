#pragma once

#include "modass/color.hpp"

#include <array>
#include <cstddef>

namespace modass {

enum class Layer : std::size_t {
    Primary = 0,
    Secondary = 1,
    Outline = 2,
    Shadow = 3,
};

enum class MaterialKind {
    Solid,
    QuadGradient,
};

struct Material {
    MaterialKind kind = MaterialKind::Solid;
    // VSFilterMod order: left-top, right-top, left-bottom, right-bottom.
    std::array<Color, 4> corners{};

    static Material solid(Color color) {
        return Material{MaterialKind::Solid, {color, color, color, color}};
    }

    Color sample(double u, double v) const;
};

constexpr std::size_t layer_index(Layer layer) {
    return static_cast<std::size_t>(layer);
}

}  // namespace modass
