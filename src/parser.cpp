#include "modass/parser.hpp"

#include "modass/evaluator.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <unordered_map>
#include <string>
#include <vector>

namespace modass {
namespace {

std::string_view trim(std::string_view value) {
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) {
        value.remove_prefix(1);
    }
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) {
        value.remove_suffix(1);
    }
    return value;
}

std::optional<double> parse_number(std::string_view value) {
    const std::string copy(trim(value));
    if (copy.empty()) {
        return std::nullopt;
    }
    char* end = nullptr;
    const double result = std::strtod(copy.c_str(), &end);
    if (end != copy.c_str() + copy.size()) {
        return std::nullopt;
    }
    return result;
}

std::string lowercase(std::string_view value) {
    std::string result(value);
    std::transform(result.begin(), result.end(), result.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return result;
}

int parse_integer_or(std::string_view value, int fallback) {
    const auto number = parse_number(value);
    return number ? static_cast<int>(*number) : fallback;
}

std::vector<std::string_view> split_csv(std::string_view value, std::size_t expected_fields = 0) {
    std::vector<std::string_view> result;
    std::size_t start = 0;
    while (start <= value.size()) {
        if (expected_fields > 0 && result.size() + 1 == expected_fields) {
            result.push_back(trim(value.substr(start)));
            break;
        }
        const auto comma = value.find(',', start);
        if (comma == std::string_view::npos) {
            result.push_back(trim(value.substr(start)));
            break;
        }
        result.push_back(trim(value.substr(start, comma - start)));
        start = comma + 1;
    }
    return result;
}

std::unordered_map<std::string, std::size_t> make_field_map(
    const std::vector<std::string_view>& names) {
    std::unordered_map<std::string, std::size_t> result;
    for (std::size_t i = 0; i < names.size(); ++i) result.emplace(lowercase(names[i]), i);
    return result;
}

std::string_view field_or(const std::vector<std::string_view>& fields,
                          const std::unordered_map<std::string, std::size_t>& indices,
                          std::string_view name) {
    const auto found = indices.find(std::string(name));
    if (found == indices.end() || found->second >= fields.size()) return {};
    return fields[found->second];
}

std::vector<std::string_view> split_arguments(std::string_view value) {
    std::vector<std::string_view> result;
    std::size_t start = 0;
    int depth = 0;
    for (std::size_t i = 0; i < value.size(); ++i) {
        if (value[i] == '(') {
            ++depth;
        } else if (value[i] == ')') {
            --depth;
        } else if (value[i] == ',' && depth == 0) {
            result.push_back(trim(value.substr(start, i - start)));
            start = i + 1;
        }
    }
    result.push_back(trim(value.substr(start)));
    return result;
}

std::optional<Layer> parse_layer(char digit) {
    switch (digit) {
        case '1': return Layer::Primary;
        case '2': return Layer::Secondary;
        case '3': return Layer::Outline;
        case '4': return Layer::Shadow;
        default: return std::nullopt;
    }
}

void set_solid_color(Material& material, Color color) {
    for (auto& corner : material.corners) {
        corner.r = color.r;
        corner.g = color.g;
        corner.b = color.b;
    }
    if (material.kind == MaterialKind::Solid) {
        material.corners = {material.corners[0], material.corners[0],
                            material.corners[0], material.corners[0]};
    }
}

bool apply_gradient_color(StyleState& state, Layer layer, std::string_view value) {
    if (value.size() < 2 || value.front() != '(' || value.back() != ')') {
        return false;
    }
    const auto args = split_arguments(value.substr(1, value.size() - 2));
    if (args.size() != 4) {
        return false;
    }
    auto& material = state.materials[layer_index(layer)];
    std::array<Color, 4> colors{};
    for (std::size_t i = 0; i < colors.size(); ++i) {
        const auto parsed = parse_ass_color(args[i]);
        if (!parsed) {
            return false;
        }
        colors[i] = *parsed;
        // Color tags do not replace independently specified alpha.
        colors[i].opacity = material.corners[i].opacity;
    }
    material.kind = MaterialKind::QuadGradient;
    material.corners = colors;
    return true;
}

bool apply_gradient_alpha(StyleState& state, Layer layer, std::string_view value) {
    if (value.size() < 2 || value.front() != '(' || value.back() != ')') {
        return false;
    }
    const auto args = split_arguments(value.substr(1, value.size() - 2));
    if (args.size() != 4) {
        return false;
    }
    auto& material = state.materials[layer_index(layer)];
    for (std::size_t i = 0; i < material.corners.size(); ++i) {
        const auto opacity = parse_ass_opacity(args[i]);
        if (!opacity) {
            return false;
        }
        material.corners[i].opacity = *opacity;
    }
    material.kind = MaterialKind::QuadGradient;
    return true;
}

struct TransformParts {
    double start_ms = 0.0;
    double end_ms = 0.0;
    double acceleration = 1.0;
    std::string_view tags;
};

std::optional<TransformParts> parse_transform(std::string_view value, double duration_ms) {
    if (value.size() < 2 || value.front() != '(' || value.back() != ')') {
        return std::nullopt;
    }
    const auto args = split_arguments(value.substr(1, value.size() - 2));
    if (args.empty()) {
        return std::nullopt;
    }
    TransformParts result;
    result.end_ms = duration_ms;
    if (args.size() == 1) {
        result.tags = args[0];
    } else if (args.size() == 2) {
        const auto acceleration = parse_number(args[0]);
        if (!acceleration) return std::nullopt;
        result.acceleration = *acceleration;
        result.tags = args[1];
    } else if (args.size() == 3) {
        const auto start = parse_number(args[0]);
        const auto end = parse_number(args[1]);
        if (!start || !end) return std::nullopt;
        result.start_ms = *start;
        result.end_ms = *end;
        result.tags = args[2];
    } else if (args.size() == 4) {
        const auto start = parse_number(args[0]);
        const auto end = parse_number(args[1]);
        const auto acceleration = parse_number(args[2]);
        if (!start || !end || !acceleration) return std::nullopt;
        result.start_ms = *start;
        result.end_ms = *end;
        result.acceleration = *acceleration;
        result.tags = args[3];
    } else {
        return std::nullopt;
    }
    return result;
}

void apply_transform(StyleState& state, std::string_view value, double duration_ms,
                     std::vector<std::string>& unknown_tags) {
    const auto transform = parse_transform(value, duration_ms);
    if (!transform) {
        unknown_tags.emplace_back("t" + std::string(value));
        return;
    }
    const auto fsp = transform->tags.find("\\fsp");
    if (fsp == std::string_view::npos) {
        unknown_tags.emplace_back("t" + std::string(value));
        return;
    }
    std::size_t number_start = fsp + 4;
    std::size_t number_end = number_start;
    while (number_end < transform->tags.size() && transform->tags[number_end] != '\\') {
        ++number_end;
    }
    const auto target = parse_number(transform->tags.substr(number_start, number_end - number_start));
    if (!target) {
        unknown_tags.emplace_back("t" + std::string(value));
        return;
    }
    const double from = evaluate_spacing(state, transform->start_ms);
    state.spacing_animations.push_back(ScalarAnimation{
        transform->start_ms,
        transform->end_ms,
        transform->acceleration,
        from,
        *target,
    });
}

struct KaraokeParseState {
    double cursor_ms = 0.0;
    double duration_ms = 0.0;
    KaraokeMode mode = KaraokeMode::None;
    bool pending = false;
};

void apply_override(std::string_view block, StyleState& state, const StyleState& base,
                    Event& event, KaraokeParseState& karaoke,
                    const std::unordered_map<std::string, StyleState>* styles = nullptr) {
    std::size_t cursor = 0;
    while (cursor < block.size()) {
        const auto slash = block.find('\\', cursor);
        if (slash == std::string_view::npos) break;
        cursor = slash + 1;
        const std::size_t name_start = cursor;
        // ASS tags may start with a layer number (\1c, \3vc), but digits after
        // an alphabetic name are the value (\blur5, \fsp15).
        if (block.substr(cursor, 2) == "fn") {
            cursor += 2;
        } else if (cursor < block.size() && block[cursor] == 'r') {
            ++cursor;
        } else if (cursor < block.size() && std::isdigit(static_cast<unsigned char>(block[cursor]))) {
            ++cursor;
            while (cursor < block.size() &&
                   (std::isalpha(static_cast<unsigned char>(block[cursor])) || block[cursor] == '_')) {
                ++cursor;
            }
        } else {
            while (cursor < block.size() &&
                   (std::isalpha(static_cast<unsigned char>(block[cursor])) || block[cursor] == '_')) {
                ++cursor;
            }
        }
        if (cursor == name_start) continue;
        const std::string name(block.substr(name_start, cursor - name_start));

        std::string_view value;
        if (cursor < block.size() && block[cursor] == '(') {
            const std::size_t value_start = cursor;
            int depth = 0;
            do {
                if (block[cursor] == '(') ++depth;
                if (block[cursor] == ')') --depth;
                ++cursor;
            } while (cursor < block.size() && depth > 0);
            value = block.substr(value_start, cursor - value_start);
        } else {
            const std::size_t value_start = cursor;
            while (cursor < block.size() && block[cursor] != '\\') ++cursor;
            value = trim(block.substr(value_start, cursor - value_start));
        }

        bool handled = false;
        if (name == "r") {
            const std::string requested_style(trim(value));
            if (!requested_style.empty() && styles) {
                const auto found = styles->find(requested_style);
                state = found == styles->end() ? base : found->second;
            } else {
                state = base;
            }
            handled = true;
        } else if (name == "k" || name == "K" || name == "kf" || name == "ko") {
            const auto centiseconds = parse_number(value);
            if (centiseconds) {
                // A duration without a text payload is a deliberate silent lead-in.
                if (karaoke.pending) karaoke.cursor_ms += karaoke.duration_ms;
                karaoke.duration_ms = std::max(0.0, *centiseconds * 10.0);
                karaoke.mode = (name == "kf" || name == "K")
                                    ? KaraokeMode::Sweep
                                    : (name == "ko" ? KaraokeMode::Outline
                                                    : KaraokeMode::Instant);
                karaoke.pending = true;
                handled = true;
            }
        } else if (name == "fad") {
            if (value.size() >= 2 && value.front() == '(' && value.back() == ')') {
                const auto args = split_arguments(value.substr(1, value.size() - 2));
                if (args.size() == 2) {
                    const auto in = parse_number(args[0]);
                    const auto out = parse_number(args[1]);
                    if (in && out) {
                        event.fade_in_ms = *in;
                        event.fade_out_ms = *out;
                        handled = true;
                    }
                }
            }
        } else if (name == "t") {
            apply_transform(state, value, event.duration_ms, event.unknown_tags);
            handled = true;
        } else if (name == "pos" || name == "org" || name == "move" ||
                   name == "clip" || name == "iclip") {
            if (value.size() >= 2 && value.front() == '(' && value.back() == ')') {
                const auto args = split_arguments(value.substr(1, value.size() - 2));
                if (name == "pos" && args.size() == 2) {
                    const auto x = parse_number(args[0]);
                    const auto y = parse_number(args[1]);
                    if (x && y) {
                        state.position = Point{*x, *y};
                        state.move.reset();
                        handled = true;
                    }
                } else if (name == "org" && args.size() == 2) {
                    const auto x = parse_number(args[0]);
                    const auto y = parse_number(args[1]);
                    if (x && y) {
                        state.origin = Point{*x, *y};
                        handled = true;
                    }
                } else if (name == "move" && (args.size() == 4 || args.size() == 6)) {
                    const auto x1 = parse_number(args[0]);
                    const auto y1 = parse_number(args[1]);
                    const auto x2 = parse_number(args[2]);
                    const auto y2 = parse_number(args[3]);
                    const auto t1 = args.size() == 6 ? parse_number(args[4]) : std::optional<double>(0.0);
                    const auto t2 = args.size() == 6 ? parse_number(args[5])
                                                     : std::optional<double>(event.duration_ms);
                    if (x1 && y1 && x2 && y2 && t1 && t2) {
                        state.move = MoveSpec{Point{*x1, *y1}, Point{*x2, *y2}, *t1, *t2};
                        state.position.reset();
                        handled = true;
                    }
                } else if ((name == "clip" || name == "iclip") && args.size() == 4) {
                    const auto left = parse_number(args[0]);
                    const auto top = parse_number(args[1]);
                    const auto right = parse_number(args[2]);
                    const auto bottom = parse_number(args[3]);
                    if (left && top && right && bottom) {
                        state.clip = ClipRect{*left, *top, *right, *bottom, name == "iclip"};
                        state.vector_clip.reset();
                        handled = true;
                    }
                } else if (name == "clip" || name == "iclip") {
                    int drawing_scale = 1;
                    std::string_view drawing;
                    if (args.size() == 1) {
                        drawing = args[0];
                    } else if (args.size() == 2) {
                        drawing_scale = parse_integer_or(args[0], 1);
                        drawing = args[1];
                    }
                    if (!drawing.empty()) {
                        state.vector_clip = VectorClip{
                            std::max(1, drawing_scale), std::string(drawing), name == "iclip"};
                        state.clip.reset();
                        handled = true;
                    }
                }
            }
        } else if (name == "fsp" || name == "blur" || name == "bord" || name == "shad" ||
                   name == "fs" || name == "fscx" || name == "fscy" || name == "an" ||
                   name == "frz" || name == "fr") {
            const auto number = parse_number(value);
            if (number) {
                if (name == "fsp") state.spacing = *number;
                if (name == "blur") state.blur = *number;
                if (name == "bord") state.outline = *number;
                if (name == "shad") state.shadow = *number;
                if (name == "fs") state.font_size = *number;
                if (name == "fscx") state.scale_x = *number;
                if (name == "fscy") state.scale_y = *number;
                if (name == "an") state.alignment = static_cast<int>(*number);
                if (name == "frz" || name == "fr") state.rotation_z = *number;
                handled = true;
            }
        } else if (name == "fn") {
            state.font_name = std::string(trim(value));
            handled = !state.font_name.empty();
        } else if (name == "q") {
            const auto number = parse_number(value);
            if (number && *number >= 0.0 && *number <= 3.0) {
                state.wrap_style = static_cast<int>(*number);
            } else {
                state.wrap_style = base.wrap_style;
            }
            event.wrap_style = state.wrap_style;
            handled = true;
        } else if (name == "b" || name == "i") {
            const auto number = parse_number(value);
            if (number) {
                if (name == "b") state.bold = *number != 0.0;
                if (name == "i") state.italic = *number != 0.0;
                handled = true;
            }
        } else if (name.size() == 2 && name[1] == 'c') {
            const auto layer = parse_layer(name[0]);
            const auto color = parse_ass_color(value);
            if (layer && color) {
                set_solid_color(state.materials[layer_index(*layer)], *color);
                handled = true;
            }
        } else if (name.size() == 3 && name.substr(1) == "vc") {
            const auto layer = parse_layer(name[0]);
            handled = layer && apply_gradient_color(state, *layer, value);
        } else if (name.size() == 3 && name.substr(1) == "va") {
            const auto layer = parse_layer(name[0]);
            handled = layer && apply_gradient_alpha(state, *layer, value);
        }
        if (!handled) {
            event.unknown_tags.push_back(name + std::string(value));
        }
    }
}

std::optional<double> parse_ass_timestamp(std::string_view value) {
    value = trim(value);
    const auto first = value.find(':');
    const auto second = first == std::string_view::npos ? first : value.find(':', first + 1);
    if (first == std::string_view::npos || second == std::string_view::npos) return std::nullopt;
    const auto hours = parse_number(value.substr(0, first));
    const auto minutes = parse_number(value.substr(first + 1, second - first - 1));
    const auto seconds = parse_number(value.substr(second + 1));
    if (!hours || !minutes || !seconds) return std::nullopt;
    return ((*hours * 60.0 + *minutes) * 60.0 + *seconds) * 1000.0;
}

void append_plain_text(Event& event, std::string_view text, const StyleState& style,
                       KaraokeParseState& karaoke) {
    std::string chunk;
    bool emitted_text = false;
    const auto flush = [&]() {
        if (!chunk.empty()) {
            TextRun run{std::move(chunk), style};
            if (karaoke.pending) {
                run.karaoke_mode = karaoke.mode;
                run.karaoke_start_ms = karaoke.cursor_ms;
                run.karaoke_duration_ms = karaoke.duration_ms;
            }
            event.runs.push_back(std::move(run));
            chunk.clear();
            emitted_text = true;
        }
    };
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\\' && i + 1 < text.size()) {
            const char escape = text[i + 1];
            if (escape == 'N' || escape == 'n') {
                flush();
                TextRun line_break{"\n", style};
                line_break.soft_line_break = escape == 'n';
                event.runs.push_back(std::move(line_break));
                ++i;
                continue;
            }
            if (escape == 'h') {
                chunk.append("\xC2\xA0");
                ++i;
                continue;
            }
        }
        chunk.push_back(text[i]);
    }
    flush();
    if (karaoke.pending && emitted_text) {
        karaoke.cursor_ms += karaoke.duration_ms;
        karaoke.duration_ms = 0.0;
        karaoke.mode = KaraokeMode::None;
        karaoke.pending = false;
    }
}

}  // namespace

StyleState default_style_state() {
    StyleState state;
    state.materials[layer_index(Layer::Primary)] = Material::solid(Color{255, 255, 255, 255});
    state.materials[layer_index(Layer::Secondary)] = Material::solid(Color{255, 0, 0, 255});
    state.materials[layer_index(Layer::Outline)] = Material::solid(Color{0, 0, 0, 255});
    state.materials[layer_index(Layer::Shadow)] = Material::solid(Color{0, 0, 0, 255});
    return state;
}

Event parse_event_text_internal(
    std::string_view text, double duration_ms, const StyleState& base_style,
    const std::unordered_map<std::string, StyleState>* styles) {
    Event event;
    event.duration_ms = duration_ms;
    event.wrap_style = base_style.wrap_style;
    const StyleState base = base_style;
    StyleState current = base;
    KaraokeParseState karaoke;
    std::size_t cursor = 0;
    while (cursor < text.size()) {
        if (text[cursor] == '{') {
            const auto close = text.find('}', cursor + 1);
            if (close == std::string_view::npos) {
                append_plain_text(event, text.substr(cursor), current, karaoke);
                break;
            }
            apply_override(text.substr(cursor + 1, close - cursor - 1),
                           current, base, event, karaoke, styles);
            cursor = close + 1;
        } else {
            const auto open = text.find('{', cursor);
            const auto end = open == std::string_view::npos ? text.size() : open;
            if (end > cursor) {
                append_plain_text(event, text.substr(cursor, end - cursor), current, karaoke);
            }
            cursor = end;
        }
    }
    return event;
}

Event parse_event_text(std::string_view text, double duration_ms, const StyleState& base_style) {
    return parse_event_text_internal(text, duration_ms, base_style, nullptr);
}

Event parse_event_text(std::string_view text, double duration_ms) {
    return parse_event_text(text, duration_ms, default_style_state());
}

Document parse_ass_document(std::string_view ass_document) {
    if (ass_document.size() >= 3 &&
        static_cast<unsigned char>(ass_document[0]) == 0xefU &&
        static_cast<unsigned char>(ass_document[1]) == 0xbbU &&
        static_cast<unsigned char>(ass_document[2]) == 0xbfU) {
        ass_document.remove_prefix(3);
    }
    Document document;
    document.styles.emplace("Default", default_style_state());
    std::string section;
    std::vector<std::string_view> style_format;
    std::vector<std::string_view> event_format;

    std::size_t line_start = 0;
    while (line_start < ass_document.size()) {
        const auto line_end_pos = ass_document.find_first_of("\r\n", line_start);
        const auto line_end = line_end_pos == std::string_view::npos ? ass_document.size() : line_end_pos;
        const std::string_view line = trim(ass_document.substr(line_start, line_end - line_start));

        if (line.size() >= 2 && line.front() == '[' && line.back() == ']') {
            section = lowercase(line.substr(1, line.size() - 2));
        } else if (!line.empty() && line.front() != ';') {
            const auto colon = line.find(':');
            if (colon != std::string_view::npos) {
                const std::string key = lowercase(trim(line.substr(0, colon)));
                const std::string_view value = trim(line.substr(colon + 1));
                if (section == "script info") {
                    if (key == "playresx") document.play_res_x = parse_integer_or(value, document.play_res_x);
                    if (key == "playresy") document.play_res_y = parse_integer_or(value, document.play_res_y);
                    if (key == "wrapstyle") {
                        document.wrap_style = std::clamp(parse_integer_or(value, 0), 0, 3);
                        for (auto& [name, style] : document.styles) {
                            (void)name;
                            style.wrap_style = document.wrap_style;
                        }
                    }
                    if (key == "scaledborderandshadow") {
                        const std::string flag = lowercase(value);
                        document.scaled_border_and_shadow = flag == "yes" || flag == "true" || flag == "1";
                    }
                } else if (section == "v4+ styles" || section == "v4 styles") {
                    if (key == "format") {
                        style_format = split_csv(value);
                    } else if (key == "style" && !style_format.empty()) {
                        const auto fields = split_csv(value, style_format.size());
                        const auto indices = make_field_map(style_format);
                        StyleState style = default_style_state();
                        style.wrap_style = document.wrap_style;
                        const std::string name(field_or(fields, indices, "name"));
                        const auto set_color = [&](std::string_view field_name, Layer layer) {
                            const auto parsed = parse_ass_color(field_or(fields, indices, field_name));
                            if (parsed) style.materials[layer_index(layer)] = Material::solid(*parsed);
                        };
                        const auto set_number = [&](std::string_view field_name, double& target) {
                            if (const auto parsed = parse_number(field_or(fields, indices, field_name))) {
                                target = *parsed;
                            }
                        };
                        if (const auto font = field_or(fields, indices, "fontname"); !font.empty()) {
                            style.font_name = std::string(font);
                        }
                        set_number("fontsize", style.font_size);
                        set_number("scalex", style.scale_x);
                        set_number("scaley", style.scale_y);
                        set_number("spacing", style.spacing);
                        set_number("outline", style.outline);
                        set_number("shadow", style.shadow);
                        style.bold = parse_integer_or(field_or(fields, indices, "bold"), 0) != 0;
                        style.italic = parse_integer_or(field_or(fields, indices, "italic"), 0) != 0;
                        style.alignment = parse_integer_or(field_or(fields, indices, "alignment"), 2);
                        style.margin_l = parse_integer_or(field_or(fields, indices, "marginl"), 20);
                        style.margin_r = parse_integer_or(field_or(fields, indices, "marginr"), 20);
                        style.margin_v = parse_integer_or(field_or(fields, indices, "marginv"), 20);
                        set_color("primarycolour", Layer::Primary);
                        set_color("secondarycolour", Layer::Secondary);
                        set_color("outlinecolour", Layer::Outline);
                        set_color("backcolour", Layer::Shadow);
                        if (!name.empty()) document.styles.insert_or_assign(name, std::move(style));
                    }
                } else if (section == "events") {
                    if (key == "format") {
                        event_format = split_csv(value);
                    } else if ((key == "dialogue" || key == "comment") && !event_format.empty()) {
                        const auto fields = split_csv(value, event_format.size());
                        const auto indices = make_field_map(event_format);
                        const auto start = parse_ass_timestamp(field_or(fields, indices, "start"));
                        const auto end = parse_ass_timestamp(field_or(fields, indices, "end"));
                        const std::string style_name(field_or(fields, indices, "style"));
                        const auto style_it = document.styles.find(style_name);
                        const StyleState& base = style_it == document.styles.end()
                                                     ? document.styles.at("Default")
                                                     : style_it->second;
                        const double duration = start && end ? std::max(0.0, *end - *start) : 0.0;
                        Event event = parse_event_text_internal(
                            field_or(fields, indices, "text"), duration, base, &document.styles);
                        event.layer = parse_integer_or(field_or(fields, indices, "layer"), 0);
                        event.style_name = style_name.empty() ? "Default" : style_name;
                        event.start_ms = start.value_or(0.0);
                        event.end_ms = end.value_or(event.start_ms + duration);
                        const int margin_l = parse_integer_or(field_or(fields, indices, "marginl"), 0);
                        const int margin_r = parse_integer_or(field_or(fields, indices, "marginr"), 0);
                        const int margin_v = parse_integer_or(field_or(fields, indices, "marginv"), 0);
                        for (auto& run : event.runs) {
                            if (margin_l != 0) run.style.margin_l = margin_l;
                            if (margin_r != 0) run.style.margin_r = margin_r;
                            if (margin_v != 0) run.style.margin_v = margin_v;
                        }
                        if (key == "dialogue") document.events.push_back(std::move(event));
                    }
                }
            }
        }

        if (line_end_pos == std::string_view::npos) break;
        line_start = line_end + 1;
        if (line_start < ass_document.size() && ass_document[line_end] == '\r' &&
            ass_document[line_start] == '\n') {
            ++line_start;
        }
    }
    return document;
}

std::optional<Event> parse_first_dialogue(std::string_view ass_document) {
    auto document = parse_ass_document(ass_document);
    if (!document.events.empty()) return std::move(document.events.front());
    return std::nullopt;
}

}  // namespace modass
