#pragma once

#include "modass/text_renderer.hpp"

#include <cstddef>
#include <cstdint>

namespace modass {

// Blends a straight-alpha RGBA subtitle image into AviSynth-style BGRA pixels.
// The pitch may be negative so callers can expose bottom-up RGB frames as a
// logical top-down image.
void blend_bgra32(const Image& overlay, std::uint8_t* top_row,
                  std::ptrdiff_t pitch, int width, int height);

struct PlanarYuv8View {
    std::uint8_t* y = nullptr;
    std::uint8_t* u = nullptr;
    std::uint8_t* v = nullptr;
    std::ptrdiff_t pitch_y = 0;
    std::ptrdiff_t pitch_u = 0;
    std::ptrdiff_t pitch_v = 0;
    int width = 0;
    int height = 0;
    int chroma_shift_x = 1;
    int chroma_shift_y = 1;
};

enum class YuvMatrix {
    Bt601,
    Bt709,
};

// Direct limited-range composition for common MeGUI/AviSynth planar 8-bit YUV
// formats (4:2:0, 4:2:2 and 4:4:4).
void blend_yuv_planar8(const Image& overlay, const PlanarYuv8View& frame,
                       YuvMatrix matrix = YuvMatrix::Bt709);

}  // namespace modass
