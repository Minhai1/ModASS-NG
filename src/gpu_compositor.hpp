#pragma once

#include "modass/material.hpp"
#include "modass/text_renderer.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace modass::detail {

struct PixelClipRect {
    float left = 0.0F;
    float top = 0.0F;
    float right = 0.0F;
    float bottom = 0.0F;
    bool inverse = false;
};

struct PixelHorizontalClip {
    float left = 0.0F;
    float right = 0.0F;
};

struct CompositeCommand {
    const std::vector<std::uint8_t>* mask = nullptr;
    const std::vector<std::uint8_t>* vector_clip_mask = nullptr;
    bool vector_clip_inverse = false;
    Material material;
    int left = 0;
    int top = 0;
    int right = 1;
    int bottom = 1;
    float event_opacity = 1.0F;
    bool cacheable = false;
    std::uint64_t cache_key = 0;
    std::optional<PixelClipRect> rectangular_clip;
    std::optional<PixelHorizontalClip> horizontal_clip;
};

bool d3d11_compositor_available();
bool composite_d3d11(int width, int height, Color background,
                     const std::vector<CompositeCommand>& commands,
                     Image& output, std::string& error);

}  // namespace modass::detail
