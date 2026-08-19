#pragma once

#include "modass/model.hpp"

#include <filesystem>

namespace modass {

// Diagnostic material preview. It intentionally does not rasterize glyphs yet.
void write_material_preview(
    const Event& event,
    const std::filesystem::path& output,
    int width = 900,
    int height = 240,
    double time_ms = 0.0);

}  // namespace modass
