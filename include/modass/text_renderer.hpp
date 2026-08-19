#pragma once

#include "modass/model.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace modass {

struct Image {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> rgba;
};

enum class RenderBackend {
    CpuReference,
    Auto,
    D3D11,
};

struct TextRenderOptions {
    int width = 1280;
    int height = 720;
    double time_ms = 0.0;
    std::optional<std::filesystem::path> font_file;
    Color background{18, 18, 24, 255};
    RenderBackend backend = RenderBackend::CpuReference;
    std::optional<double> event_opacity_override;
};

struct TextRenderCacheStats {
    std::uint64_t font_hits = 0;
    std::uint64_t font_misses = 0;
    std::uint64_t shape_hits = 0;
    std::uint64_t shape_misses = 0;
    std::uint64_t raster_hits = 0;
    std::uint64_t raster_misses = 0;
};

struct FontResolution {
    std::filesystem::path path;
    long face_index = 0;
};

Image render_event_text(const Document& document, std::size_t event_index,
                        const TextRenderOptions& options = {});
Image render_document_frame(const Document& document, double global_time_ms,
                            const TextRenderOptions& options = {});
void write_text_preview(const Document& document, std::size_t event_index,
                        const std::filesystem::path& output,
                        const TextRenderOptions& options = {});
void write_document_frame(const Document& document, double global_time_ms,
                          const std::filesystem::path& output,
                          const TextRenderOptions& options = {});
TextRenderCacheStats text_render_cache_stats();
void clear_text_render_cache();
bool gpu_backend_available();
const char* last_render_backend_name();
FontResolution resolve_font_for_text(std::string_view requested, std::string_view text);

}  // namespace modass
