#include "modass/reference_renderer.hpp"

#include "modass/evaluator.hpp"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <vector>

namespace modass {
namespace {

std::size_t utf8_codepoints(const std::string& text) {
    std::size_t count = 0;
    for (const unsigned char byte : text) {
        if ((byte & 0xc0U) != 0x80U) ++count;
    }
    return std::max<std::size_t>(count, 1);
}

Color composite_over_checker(Color source, int x, int y, double event_opacity) {
    const std::uint8_t checker = ((x / 12 + y / 12) % 2 == 0) ? 48 : 72;
    const double alpha = (static_cast<double>(source.opacity) / 255.0) * event_opacity;
    auto blend = [checker, alpha](std::uint8_t channel) {
        return static_cast<std::uint8_t>(std::clamp(
            static_cast<int>(channel * alpha + checker * (1.0 - alpha)), 0, 255));
    };
    return Color{blend(source.r), blend(source.g), blend(source.b), 255};
}

}  // namespace

void write_material_preview(const Event& event, const std::filesystem::path& output,
                            int width, int height, double time_ms) {
    if (width < 8 || height < 8) {
        throw std::invalid_argument("preview dimensions are too small");
    }
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width * height * 3), 0);
    const std::array<Layer, 3> rows{Layer::Primary, Layer::Outline, Layer::Shadow};
    const int row_height = height / static_cast<int>(rows.size());
    const double event_opacity = evaluate_event_opacity(event, time_ms);

    std::size_t total_units = 0;
    for (const auto& run : event.runs) total_units += utf8_codepoints(run.text);
    total_units = std::max<std::size_t>(total_units, 1);

    int x_start = 0;
    std::size_t consumed_units = 0;
    for (std::size_t run_index = 0; run_index < event.runs.size(); ++run_index) {
        const auto& run = event.runs[run_index];
        consumed_units += utf8_codepoints(run.text);
        const int x_end = run_index + 1 == event.runs.size()
                              ? width
                              : static_cast<int>((consumed_units * static_cast<std::size_t>(width)) /
                                                 total_units);
        for (std::size_t row = 0; row < rows.size(); ++row) {
            const auto& material = run.style.materials[layer_index(rows[row])];
            const int y_start = static_cast<int>(row) * row_height;
            const int y_end = row + 1 == rows.size() ? height : y_start + row_height;
            for (int y = y_start; y < y_end; ++y) {
                const double v = y_end - y_start <= 1
                                     ? 0.0
                                     : static_cast<double>(y - y_start) / (y_end - y_start - 1);
                for (int x = x_start; x < x_end; ++x) {
                    const double u = x_end - x_start <= 1
                                         ? 0.0
                                         : static_cast<double>(x - x_start) / (x_end - x_start - 1);
                    const Color color = composite_over_checker(material.sample(u, v), x, y,
                                                               event_opacity);
                    const auto offset = static_cast<std::size_t>((y * width + x) * 3);
                    pixels[offset] = color.r;
                    pixels[offset + 1] = color.g;
                    pixels[offset + 2] = color.b;
                }
            }
        }
        x_start = x_end;
    }

    std::ofstream stream(output, std::ios::binary);
    if (!stream) throw std::runtime_error("could not open preview output");
    stream << "P6\n" << width << ' ' << height << "\n255\n";
    stream.write(reinterpret_cast<const char*>(pixels.data()),
                 static_cast<std::streamsize>(pixels.size()));
    if (!stream) throw std::runtime_error("could not write preview output");
}

}  // namespace modass
