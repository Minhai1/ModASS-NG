#include "modass/video_compositor.hpp"

#include <algorithm>
#include <cstdint>
#include <stdexcept>

namespace modass {
namespace {

std::uint8_t blend_channel(std::uint8_t destination, int source, int alpha) {
    return static_cast<std::uint8_t>(
        (source * alpha + destination * (255 - alpha) + 127) / 255);
}

int limited_y(std::uint8_t r, std::uint8_t g, std::uint8_t b, YuvMatrix matrix) {
    if (matrix == YuvMatrix::Bt601) {
        return std::clamp(16 + ((66 * r + 129 * g + 25 * b + 128) >> 8), 16, 235);
    }
    return std::clamp(16 + ((47 * r + 157 * g + 16 * b + 128) >> 8), 16, 235);
}

int limited_u(std::uint8_t r, std::uint8_t g, std::uint8_t b, YuvMatrix matrix) {
    if (matrix == YuvMatrix::Bt601) {
        return std::clamp(128 + ((-38 * r - 74 * g + 112 * b + 128) >> 8), 16, 240);
    }
    return std::clamp(128 + ((-26 * r - 87 * g + 112 * b + 128) >> 8), 16, 240);
}

int limited_v(std::uint8_t r, std::uint8_t g, std::uint8_t b, YuvMatrix matrix) {
    if (matrix == YuvMatrix::Bt601) {
        return std::clamp(128 + ((112 * r - 94 * g - 18 * b + 128) >> 8), 16, 240);
    }
    return std::clamp(128 + ((112 * r - 102 * g - 10 * b + 128) >> 8), 16, 240);
}

void validate_overlay(const Image& overlay, int width, int height) {
    if (width <= 0 || height <= 0 || overlay.width != width || overlay.height != height ||
        overlay.rgba.size() != static_cast<std::size_t>(width) * height * 4) {
        throw std::invalid_argument("subtitle overlay dimensions do not match the video frame");
    }
}

}  // namespace

void blend_bgra32(const Image& overlay, std::uint8_t* top_row,
                  std::ptrdiff_t pitch, int width, int height) {
    validate_overlay(overlay, width, height);
    if (!top_row) throw std::invalid_argument("BGRA destination is null");

    for (int y = 0; y < height; ++y) {
        auto* destination = top_row + static_cast<std::ptrdiff_t>(y) * pitch;
        const auto* source = overlay.rgba.data() + static_cast<std::size_t>(y) * width * 4;
        for (int x = 0; x < width; ++x) {
            const int alpha = source[3];
            destination[0] = blend_channel(destination[0], source[2], alpha);
            destination[1] = blend_channel(destination[1], source[1], alpha);
            destination[2] = blend_channel(destination[2], source[0], alpha);
            source += 4;
            destination += 4;
        }
    }
}

void blend_yuv_planar8(const Image& overlay, const PlanarYuv8View& frame,
                       YuvMatrix matrix) {
    validate_overlay(overlay, frame.width, frame.height);
    if (!frame.y || !frame.u || !frame.v || frame.chroma_shift_x < 0 ||
        frame.chroma_shift_y < 0 || frame.chroma_shift_x > 2 ||
        frame.chroma_shift_y > 2) {
        throw std::invalid_argument("invalid planar YUV frame");
    }

    for (int y = 0; y < frame.height; ++y) {
        auto* destination = frame.y + static_cast<std::ptrdiff_t>(y) * frame.pitch_y;
        const auto* source = overlay.rgba.data() + static_cast<std::size_t>(y) * frame.width * 4;
        for (int x = 0; x < frame.width; ++x) {
            const int alpha = source[3];
            destination[x] = blend_channel(destination[x],
                                           limited_y(source[0], source[1], source[2], matrix),
                                           alpha);
            source += 4;
        }
    }

    const int block_width = 1 << frame.chroma_shift_x;
    const int block_height = 1 << frame.chroma_shift_y;
    const int chroma_width = (frame.width + block_width - 1) / block_width;
    const int chroma_height = (frame.height + block_height - 1) / block_height;

    for (int cy = 0; cy < chroma_height; ++cy) {
        auto* destination_u = frame.u + static_cast<std::ptrdiff_t>(cy) * frame.pitch_u;
        auto* destination_v = frame.v + static_cast<std::ptrdiff_t>(cy) * frame.pitch_v;
        for (int cx = 0; cx < chroma_width; ++cx) {
            std::int64_t weighted_u = 0;
            std::int64_t weighted_v = 0;
            int alpha_sum = 0;
            int samples = 0;
            for (int by = 0; by < block_height; ++by) {
                const int y = cy * block_height + by;
                if (y >= frame.height) continue;
                for (int bx = 0; bx < block_width; ++bx) {
                    const int x = cx * block_width + bx;
                    if (x >= frame.width) continue;
                    const auto source_index =
                        (static_cast<std::size_t>(y) * frame.width + x) * 4;
                    const auto* source = overlay.rgba.data() + source_index;
                    const int alpha = source[3];
                    alpha_sum += alpha;
                    weighted_u += static_cast<std::int64_t>(alpha) *
                                  limited_u(source[0], source[1], source[2], matrix);
                    weighted_v += static_cast<std::int64_t>(alpha) *
                                  limited_v(source[0], source[1], source[2], matrix);
                    ++samples;
                }
            }
            const int denominator = samples * 255;
            destination_u[cx] = static_cast<std::uint8_t>(
                (weighted_u + static_cast<std::int64_t>(destination_u[cx]) *
                                  (denominator - alpha_sum) + denominator / 2) /
                denominator);
            destination_v[cx] = static_cast<std::uint8_t>(
                (weighted_v + static_cast<std::int64_t>(destination_v[cx]) *
                                  (denominator - alpha_sum) + denominator / 2) /
                denominator);
        }
    }
}

}  // namespace modass
