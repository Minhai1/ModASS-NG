#pragma once

#include "modass/material.hpp"

#include <array>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace modass {

struct ScalarAnimation {
    double start_ms = 0.0;
    double end_ms = 0.0;
    double acceleration = 1.0;
    double from = 0.0;
    double to = 0.0;
};

struct Point {
    double x = 0.0;
    double y = 0.0;
};

struct MoveSpec {
    Point from;
    Point to;
    double start_ms = 0.0;
    double end_ms = 0.0;
};

struct ClipRect {
    double left = 0.0;
    double top = 0.0;
    double right = 0.0;
    double bottom = 0.0;
    bool inverse = false;
};

struct VectorClip {
    int scale = 1;
    std::string drawing;
    bool inverse = false;
};

struct StyleState {
    std::array<Material, 4> materials;
    std::string font_name = "Arial";
    double font_size = 48.0;
    bool bold = false;
    bool italic = false;
    double scale_x = 100.0;
    double scale_y = 100.0;
    double spacing = 0.0;
    double blur = 0.0;
    double outline = 3.0;
    double shadow = 2.0;
    int alignment = 2;
    int margin_l = 20;
    int margin_r = 20;
    int margin_v = 20;
    double rotation_z = 0.0;
    std::optional<Point> position;
    std::optional<Point> origin;
    std::optional<MoveSpec> move;
    std::optional<ClipRect> clip;
    std::optional<VectorClip> vector_clip;
    std::vector<ScalarAnimation> spacing_animations;
    int wrap_style = 0;
};

StyleState default_style_state();

enum class KaraokeMode {
    None,
    Instant,
    Sweep,
    Outline,
};

struct TextRun {
    std::string text;
    StyleState style;
    KaraokeMode karaoke_mode = KaraokeMode::None;
    double karaoke_start_ms = 0.0;
    double karaoke_duration_ms = 0.0;
    bool soft_line_break = false;
};

struct Event {
    std::vector<TextRun> runs;
    int layer = 0;
    std::string style_name = "Default";
    double start_ms = 0.0;
    double end_ms = 0.0;
    double fade_in_ms = 0.0;
    double fade_out_ms = 0.0;
    double duration_ms = 0.0;
    int wrap_style = 0;
    std::vector<std::string> unknown_tags;
};

struct Document {
    int play_res_x = 384;
    int play_res_y = 288;
    bool scaled_border_and_shadow = false;
    int wrap_style = 0;
    std::unordered_map<std::string, StyleState> styles;
    std::vector<Event> events;
};

}  // namespace modass
