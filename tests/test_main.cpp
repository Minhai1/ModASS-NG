#include "modass/evaluator.hpp"
#include "modass/parser.hpp"
#ifdef MODASS_HAS_TEXT_RENDERER
#include "modass/text_renderer.hpp"
#include "modass/video_compositor.hpp"
#endif

#include <cmath>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

void require_near(double actual, double expected, const std::string& message) {
    if (std::abs(actual - expected) > 0.001) {
        throw std::runtime_error(message + ": got " + std::to_string(actual) +
                                 ", expected " + std::to_string(expected));
    }
}

}  // namespace

int main() try {
    const auto pink = modass::parse_ass_color("&HBB66FF&");
    require(pink.has_value(), "ASS color should parse");
    require(modass::to_rgb_hex(*pink) == "#FF66BB", "ASS BGR order should convert to RGB");
    require(modass::parse_ass_opacity("&HFF&") == 0, "ASS FF alpha is transparent");

    const std::string text =
        "{\\fad(300,300)\\fsp-5\\t(0,300,\\fsp5)\\t(300,10000,\\fsp15)"
        "\\1c&HFFFFFF&\\blur5\\3vc(&HBB66FF&,&H00BBFF&,&HBB66FF&,&H00BBFF&)"
        "\\4vc(&HBB66FF&,&H00BBFF&,&HBB66FF&,&H00BBFF&)}まだ僕は僕"
        "{\\1c&HFFFFFF&\\blur5\\3vc(&H00BBFF&,&H99DD33&,&H00BBFF&,&H99DD33&)"
        "\\4vc(&H00BBFF&,&H99DD33&,&H00BBFF&,&H99DD33&)}すらやり"
        "{\\1c&HFFFFFF&\\blur5\\3vc(&H99DD33&,&HEE88BB&,&H99DD33&,&HEE88BB&)"
        "\\4vc(&H99DD33&,&HEE88BB&,&H99DD33&,&HEE88BB&)}切れない";

    const auto event = modass::parse_event_text(text, 10000.0);
    require(event.runs.size() == 3, "sample should produce three text runs");
    require(event.runs[0].text == "まだ僕は僕", "first UTF-8 run should be preserved");
    require(event.unknown_tags.empty(), "sample tags should all be recognized");
    require_near(event.fade_in_ms, 300.0, "fade-in should parse");
    require_near(event.fade_out_ms, 300.0, "fade-out should parse");

    const auto& first_outline =
        event.runs[0].style.materials[modass::layer_index(modass::Layer::Outline)];
    require(first_outline.kind == modass::MaterialKind::QuadGradient,
            "outline should use quad gradient material");
    require(modass::to_rgb_hex(first_outline.corners[0]) == "#FF66BB", "left color mismatch");
    require(modass::to_rgb_hex(first_outline.corners[1]) == "#FFBB00", "right color mismatch");
    require(modass::to_rgb_hex(first_outline.sample(0.5, 0.5)) == "#FF915E",
            "bilinear midpoint mismatch");

    require_near(modass::evaluate_spacing(event.runs[0].style, 0.0), -5.0,
                 "initial spacing mismatch");
    require_near(modass::evaluate_spacing(event.runs[0].style, 150.0), 0.0,
                 "first transform midpoint mismatch");
    require_near(modass::evaluate_spacing(event.runs[0].style, 300.0), 5.0,
                 "second transform start mismatch");
    require_near(modass::evaluate_spacing(event.runs[0].style, 5150.0), 10.0,
                 "second transform midpoint mismatch");
    require_near(modass::evaluate_event_opacity(event, 150.0), 0.5,
                 "fade-in midpoint mismatch");

    const auto moving = modass::parse_event_text(
        "{\\move(100,200,300,400,100,900)\\clip(50,60,500,600)}moving", 1000.0);
    require(moving.unknown_tags.empty(), "positioning tags should be recognized");
    const auto move_start = modass::evaluate_position(moving.runs[0].style, 100.0, 1000.0);
    const auto move_middle = modass::evaluate_position(moving.runs[0].style, 500.0, 1000.0);
    const auto move_end = modass::evaluate_position(moving.runs[0].style, 900.0, 1000.0);
    require(move_start && move_middle && move_end, "move should produce positions");
    require_near(move_start->x, 100.0, "move start x mismatch");
    require_near(move_middle->x, 200.0, "move midpoint x mismatch");
    require_near(move_middle->y, 300.0, "move midpoint y mismatch");
    require_near(move_end->x, 300.0, "move end x mismatch");
    require(moving.runs[0].style.clip.has_value(), "rectangular clip should parse");
    const auto multiline = modass::parse_event_text("first\\N{\\b1}second\\hword", 1000.0);
    require(multiline.runs.size() == 3 && multiline.runs[1].text == "\n",
            "ASS forced line breaks should become layout runs");
    require(multiline.runs[2].text == "second\xC2\xA0word",
            "ASS hard spaces should become non-breaking spaces");
    const auto soft_break = modass::parse_event_text("first\\nsecond", 1000.0);
    require(soft_break.runs.size() == 3 && soft_break.runs[1].soft_line_break,
            "ASS lowercase newline should remain distinguishable from a forced break");
    const auto wrap_override = modass::parse_event_text("{\\q3}balanced", 1000.0);
    require(wrap_override.unknown_tags.empty() &&
                wrap_override.wrap_style == 3 &&
                wrap_override.runs[0].style.wrap_style == 3,
            "q should override wrapping style without becoming an unknown tag");
    const auto transformed = modass::parse_event_text(
        "{\\pos(320,180)\\org(300,160)\\frz30"
        "\\clip(1,m 100 100 l 540 100 540 260 100 260)}rotated", 1000.0);
    require(transformed.unknown_tags.empty(), "rotation and vector clip tags should parse");
    require(transformed.runs[0].style.origin.has_value(), "rotation origin should parse");
    require_near(transformed.runs[0].style.rotation_z, 30.0, "z rotation should parse");
    require(transformed.runs[0].style.vector_clip.has_value(), "vector clip should parse");
    require(transformed.runs[0].style.vector_clip->scale == 1,
            "vector clip scale should parse");

    const std::string document_text =
        "\xEF\xBB\xBF[Script Info]\nPlayResX: 640\nPlayResY: 360\nWrapStyle: 3\n"
        "ScaledBorderAndShadow: yes\n"
        "[V4+ Styles]\n"
        "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, "
        "BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, "
        "BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
        "Style: Default,Arial,72,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,0,0,0,0,"
        "100,100,0,0,1,3,2,2,20,20,40,1\n"
        "Style: Centered,Times New Roman,60,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,0,0,0,0,"
        "100,100,0,0,1,3,2,5,20,20,80,1\n"
        "[Events]\n"
        "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
        "Dialogue: 0,0:00:00.00,0:00:10.00,Default,,0,0,0,,"
        "{\\3vc(&HBB66FF&,&H00BBFF&,&HBB66FF&,&H00BBFF&)}まだ僕は僕\n"
        "Dialogue: 0,0:00:00.00,0:00:10.00,Default,,0,0,0,,"
        "{\\rCentered\\fnKozuka Mincho Pro B}reset text\n";
    const auto document = modass::parse_ass_document(document_text);
    require(document.play_res_x == 640 && document.play_res_y == 360,
            "PlayRes should parse after a UTF-8 BOM");
    require(document.scaled_border_and_shadow, "ScaledBorderAndShadow should parse");
    require(document.wrap_style == 3 &&
                document.styles.at("Default").wrap_style == 3,
            "WrapStyle should propagate into parsed styles");
    require(document.styles.at("Default").font_size == 72.0, "style font size should parse");
    require(document.styles.at("Default").outline == 3.0, "style outline should parse");
    require(document.events.size() == 2, "document events should parse");
    require(document.events[0].runs[0].style.font_name == "Arial", "event should inherit style");
    require(document.events[1].runs[0].style.alignment == 5,
            "named style reset should apply alignment");
    require(document.events[1].runs[0].style.margin_v == 80,
            "named style reset should apply margins");
    require(document.events[1].runs[0].style.font_name == "Kozuka Mincho Pro B",
            "font-name overrides should keep their string value");
    const auto karaoke = modass::parse_event_text(
        "{\\k25}one{\\K50}two{\\kf30}three{\\ko10}four", 2000.0);
    require(karaoke.unknown_tags.empty(), "karaoke tags should be recognized");
    require(karaoke.runs.size() == 4, "karaoke tags should split timed syllable runs");
    require(karaoke.runs[0].karaoke_mode == modass::KaraokeMode::Instant,
            "k should use instant highlighting");
    require_near(karaoke.runs[0].karaoke_start_ms, 0.0,
                 "first karaoke syllable should start at zero");
    require_near(karaoke.runs[0].karaoke_duration_ms, 250.0,
                 "karaoke centiseconds should convert to milliseconds");
    require(karaoke.runs[1].karaoke_mode == modass::KaraokeMode::Sweep &&
                karaoke.runs[2].karaoke_mode == modass::KaraokeMode::Sweep,
            "K and kf should use sweep highlighting");
    require_near(karaoke.runs[1].karaoke_start_ms, 250.0,
                 "karaoke timings should accumulate");
    require_near(karaoke.runs[2].karaoke_start_ms, 750.0,
                 "third karaoke start should include earlier syllables");
    require(karaoke.runs[3].karaoke_mode == modass::KaraokeMode::Outline,
            "ko should use outline-suppressed highlighting");

#ifdef MODASS_HAS_TEXT_RENDERER
    modass::Image red_overlay;
    red_overlay.width = 2;
    red_overlay.height = 2;
    red_overlay.rgba = {
        255, 0, 0, 255, 255, 0, 0, 255,
        255, 0, 0, 255, 255, 0, 0, 255,
    };
    std::vector<std::uint8_t> bgra(16, 0);
    modass::blend_bgra32(red_overlay, bgra.data(), 8, 2, 2);
    require(bgra[0] == 0 && bgra[1] == 0 && bgra[2] == 255,
            "RGB32 compositor should convert RGBA to BGRA");

    std::vector<std::uint8_t> y_plane(4, 16);
    std::vector<std::uint8_t> u_plane(1, 128);
    std::vector<std::uint8_t> v_plane(1, 128);
    modass::PlanarYuv8View yuv_frame;
    yuv_frame.y = y_plane.data();
    yuv_frame.u = u_plane.data();
    yuv_frame.v = v_plane.data();
    yuv_frame.pitch_y = 2;
    yuv_frame.pitch_u = 1;
    yuv_frame.pitch_v = 1;
    yuv_frame.width = 2;
    yuv_frame.height = 2;
    modass::blend_yuv_planar8(red_overlay, yuv_frame, modass::YuvMatrix::Bt709);
    require(y_plane[0] == 63 && u_plane[0] == 102 && v_plane[0] == 240,
            "YUV420 compositor should use limited-range BT.709 values");

    std::fill(y_plane.begin(), y_plane.end(), 16);
    u_plane[0] = 128;
    v_plane[0] = 128;
    modass::blend_yuv_planar8(red_overlay, yuv_frame, modass::YuvMatrix::Bt601);
    require(y_plane[0] == 82 && u_plane[0] == 90 && v_plane[0] == 240,
            "YUV420 compositor should use limited-range BT.601 values");

    std::filesystem::path test_font;
#ifdef _WIN32
    test_font = "C:/Windows/Fonts/NotoSansJP-VF.ttf";
#else
    test_font = "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc";
#endif
    if (std::filesystem::exists(test_font)) {
        modass::clear_text_render_cache();
        modass::TextRenderOptions render_options;
        render_options.width = 640;
        render_options.height = 360;
        render_options.time_ms = 1000.0;
        render_options.font_file = test_font;
        const auto image = modass::render_event_text(document, 0, render_options);
        const auto cached_image = modass::render_event_text(document, 0, render_options);
        const auto cache_stats = modass::text_render_cache_stats();
        require(cache_stats.shape_misses >= 1 && cache_stats.shape_hits >= 1,
                "repeated rendering should hit the shaping cache");
        require(cache_stats.raster_misses >= 1 && cache_stats.raster_hits >= 1,
                "repeated static rendering should hit the raster cache");
        require(cached_image.rgba == image.rgba, "cached rendering must remain deterministic");
        if (modass::gpu_backend_available()) {
            auto gpu_options = render_options;
            gpu_options.backend = modass::RenderBackend::D3D11;
            const auto gpu_image = modass::render_event_text(document, 0, gpu_options);
            std::uint64_t total_difference = 0;
            for (std::size_t i = 0; i < image.rgba.size(); ++i) {
                total_difference += static_cast<std::uint64_t>(std::abs(
                    static_cast<int>(image.rgba[i]) - static_cast<int>(gpu_image.rgba[i])));
            }
            const double average_difference = static_cast<double>(total_difference) /
                                              image.rgba.size();
            require(average_difference < 0.25,
                    "D3D11 output should remain close to the CPU reference");
            require(std::string(modass::last_render_backend_name()) == "d3d11-compute",
                    "D3D11 backend should report itself");
        }
        bool has_ink = false;
        for (std::size_t i = 0; i < image.rgba.size(); i += 4) {
            if (image.rgba[i] != render_options.background.r ||
                image.rgba[i + 1] != render_options.background.g ||
                image.rgba[i + 2] != render_options.background.b) {
                has_ink = true;
                break;
            }
        }
        require(has_ink, "FreeType/HarfBuzz renderer should produce visible glyphs");

        const std::string ascii_text =
            "[Script Info]\nPlayResX: 640\nPlayResY: 360\n"
            "[V4+ Styles]\n"
            "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, "
            "BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, "
            "BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
            "Style: Default,Arial,48,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,0,0,0,0,"
            "100,100,0,0,1,2,1,5,20,20,20,1\n"
            "[Events]\n"
            "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
            "Dialogue: 0,0:00:00.00,0:00:01.00,Default,,0,0,0,,ASCII\n";
        const auto ascii_document = modass::parse_ass_document(ascii_text);
        const auto ascii_image = modass::render_event_text(ascii_document, 0, render_options);
        require(ascii_image.rgba.size() == image.rgba.size(), "ASCII text should render successfully");

        const auto ink_center_x_against = [](const modass::Image& sample,
                                             const modass::Color& background) {
            int left = sample.width;
            int right = 0;
            for (int y = 0; y < sample.height; ++y) {
                for (int x = 0; x < sample.width; ++x) {
                    const auto offset = static_cast<std::size_t>((y * sample.width + x) * 4);
                    if (sample.rgba[offset] == background.r &&
                        sample.rgba[offset + 1] == background.g &&
                        sample.rgba[offset + 2] == background.b) continue;
                    left = std::min(left, x);
                    right = std::max(right, x + 1);
                }
            }
            return (left + right) / 2.0;
        };
        const std::string margin_center_prefix =
            "[Script Info]\nPlayResX: 640\nPlayResY: 360\n"
            "[V4+ Styles]\n"
            "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, "
            "BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, "
            "BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
            "Style: Default,Arial,48,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,0,0,0,0,"
            "100,100,0,0,1,0,0,8,0,";
        const std::string margin_center_suffix =
            ",20,1\n[Events]\n"
            "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
            "Dialogue: 0,0:00:00.00,0:00:01.00,Default,,0,0,0,,CENTER\n";
        const auto symmetric_center = modass::render_event_text(
            modass::parse_ass_document(margin_center_prefix + "0" + margin_center_suffix),
            0, render_options);
        const auto asymmetric_center = modass::render_event_text(
            modass::parse_ass_document(margin_center_prefix + "100" + margin_center_suffix),
            0, render_options);
        require(std::abs((ink_center_x_against(symmetric_center, render_options.background) -
                          ink_center_x_against(asymmetric_center, render_options.background)) -
                         50.0) < 2.0,
                "center alignment should use the area between asymmetric ASS margins");

        const auto ink_height_against = [](const modass::Image& sample,
                                           const modass::Color& background) {
            int top = sample.height;
            int bottom = 0;
            for (int y = 0; y < sample.height; ++y) {
                for (int x = 0; x < sample.width; ++x) {
                    const auto offset = static_cast<std::size_t>((y * sample.width + x) * 4);
                    if (sample.rgba[offset] == background.r &&
                        sample.rgba[offset + 1] == background.g &&
                        sample.rgba[offset + 2] == background.b) continue;
                    top = std::min(top, y);
                    bottom = std::max(bottom, y + 1);
                }
            }
            return std::max(0, bottom - top);
        };
        const std::string wrap_fixture_prefix =
            "[Script Info]\nPlayResX: 320\nPlayResY: 180\nWrapStyle: ";
        const std::string wrap_fixture_suffix =
            "\n[V4+ Styles]\n"
            "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, "
            "BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, "
            "BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
            "Style: Default,Arial,32,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,0,0,0,0,"
            "100,100,0,0,1,0,0,8,20,20,20,1\n"
            "[Events]\n"
            "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
            "Dialogue: 0,0:00:00.00,0:00:02.00,Default,,0,0,0,,ONE TWO THREE FOUR FIVE SIX SEVEN EIGHT\n";
        auto wrap_options = render_options;
        wrap_options.width = 320;
        wrap_options.height = 180;
        const auto smart_wrap_document = modass::parse_ass_document(
            wrap_fixture_prefix + "0" + wrap_fixture_suffix);
        const auto no_wrap_document = modass::parse_ass_document(
            wrap_fixture_prefix + "2" + wrap_fixture_suffix);
        const auto smart_wrap_image = modass::render_event_text(
            smart_wrap_document, 0, wrap_options);
        const auto no_wrap_image = modass::render_event_text(
            no_wrap_document, 0, wrap_options);
        require(ink_height_against(smart_wrap_image, wrap_options.background) >
                    ink_height_against(no_wrap_image, wrap_options.background) * 3 / 2,
                "WrapStyle 0 should automatically create multiple balanced lines");

        const std::string soft_wrap_suffix =
            "\n[V4+ Styles]\n"
            "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, "
            "BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, "
            "BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
            "Style: Default,Arial,32,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,0,0,0,0,"
            "100,100,0,0,1,0,0,8,20,20,20,1\n"
            "[Events]\n"
            "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
            "Dialogue: 0,0:00:00.00,0:00:02.00,Default,,0,0,0,,ONE\\nTWO\n";
        const auto ignored_soft_break = modass::render_event_text(
            modass::parse_ass_document(wrap_fixture_prefix + "0" + soft_wrap_suffix),
            0, wrap_options);
        const auto forced_soft_break = modass::render_event_text(
            modass::parse_ass_document(wrap_fixture_prefix + "2" + soft_wrap_suffix),
            0, wrap_options);
        require(ink_height_against(forced_soft_break, wrap_options.background) >
                    ink_height_against(ignored_soft_break, wrap_options.background) * 3 / 2,
                "WrapStyle 2 should make lowercase n a forced line break");

        const std::string karaoke_text =
            "[Script Info]\nPlayResX: 640\nPlayResY: 360\n"
            "[V4+ Styles]\n"
            "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, "
            "BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, "
            "BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
            "Style: Default,Arial,72,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,0,0,0,0,"
            "100,100,0,0,1,0,0,5,20,20,20,1\n"
            "[Events]\n"
            "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
            "Dialogue: 0,0:00:00.00,0:00:02.00,Default,,0,0,0,,{\\kf100}KARAOKE\n";
        const auto karaoke_document = modass::parse_ass_document(karaoke_text);
        auto karaoke_options = render_options;
        karaoke_options.time_ms = 0.0;
        const auto karaoke_start =
            modass::render_event_text(karaoke_document, 0, karaoke_options);
        karaoke_options.time_ms = 500.0;
        const auto karaoke_middle =
            modass::render_event_text(karaoke_document, 0, karaoke_options);
        karaoke_options.time_ms = 1100.0;
        const auto karaoke_end =
            modass::render_event_text(karaoke_document, 0, karaoke_options);
        const auto count_red = [](const modass::Image& sample) {
            std::size_t count = 0;
            for (std::size_t i = 0; i < sample.rgba.size(); i += 4) {
                if (sample.rgba[i] > 160 && sample.rgba[i + 1] < 100 &&
                    sample.rgba[i + 2] < 100) ++count;
            }
            return count;
        };
        const auto count_white = [](const modass::Image& sample) {
            std::size_t count = 0;
            for (std::size_t i = 0; i < sample.rgba.size(); i += 4) {
                if (sample.rgba[i] > 160 && sample.rgba[i + 1] > 160 &&
                    sample.rgba[i + 2] > 160) ++count;
            }
            return count;
        };
        require(count_red(karaoke_start) > count_red(karaoke_middle) &&
                    count_red(karaoke_middle) > count_red(karaoke_end),
                "kf should sweep from secondary to primary color");
        require(count_white(karaoke_start) < count_white(karaoke_middle) &&
                    count_white(karaoke_middle) < count_white(karaoke_end),
                "kf primary-color coverage should grow over time");
        std::string karaoke_collision_text = karaoke_text;
        const auto middle_alignment = karaoke_collision_text.find(",5,20,20,20,1");
        require(middle_alignment != std::string::npos,
                "karaoke collision fixture should contain its alignment");
        karaoke_collision_text.replace(middle_alignment, 13, ",8,20,20,20,1");
        karaoke_collision_text +=
            "Dialogue: 0,0:00:00.00,0:00:02.00,Default,,0,0,0,,{\\kf100}SECOND\n";
        const auto karaoke_collision = modass::parse_ass_document(karaoke_collision_text);
        auto collision_options = karaoke_options;
        collision_options.time_ms = 500.0;
        collision_options.backend = modass::RenderBackend::CpuReference;
        collision_options.background = modass::Color{0, 0, 0, 0};
        const auto first_line =
            modass::render_event_text(karaoke_collision, 0, collision_options);
        const auto collision_frame =
            modass::render_document_frame(karaoke_collision, 500.0, collision_options);
        const auto ink_height = [](const modass::Image& sample) {
            int top = sample.height;
            int bottom = 0;
            for (int y = 0; y < sample.height; ++y) {
                for (int x = 0; x < sample.width; ++x) {
                    if (sample.rgba[static_cast<std::size_t>(
                            (y * sample.width + x) * 4 + 3)] == 0) continue;
                    top = std::min(top, y);
                    bottom = std::max(bottom, y + 1);
                }
            }
            return std::max(0, bottom - top);
        };
        require(ink_height(collision_frame) > ink_height(first_line) * 3 / 2,
                "dynamic same-layer karaoke events should use separate baselines");
        const auto ink_row_starts = [](const modass::Image& sample) {
            std::vector<int> starts;
            bool previous_has_ink = false;
            for (int y = 0; y < sample.height; ++y) {
                bool has_ink_on_row = false;
                for (int x = 0; x < sample.width; ++x) {
                    if (sample.rgba[static_cast<std::size_t>(
                            (y * sample.width + x) * 4 + 3)] != 0) {
                        has_ink_on_row = true;
                        break;
                    }
                }
                if (has_ink_on_row && !previous_has_ink) starts.push_back(y);
                previous_has_ink = has_ink_on_row;
            }
            return starts;
        };
        const auto collision_starts = ink_row_starts(collision_frame);
        require(collision_starts.size() >= 2 &&
                    collision_starts[1] - collision_starts[0] >= 70,
                "same-layer collision distance should follow the ASS/GDI text cell height");
        if (modass::gpu_backend_available()) {
            karaoke_options.time_ms = 500.0;
            karaoke_options.backend = modass::RenderBackend::D3D11;
            const auto karaoke_gpu =
                modass::render_event_text(karaoke_document, 0, karaoke_options);
            std::uint64_t karaoke_difference = 0;
            for (std::size_t i = 0; i < karaoke_middle.rgba.size(); ++i) {
                karaoke_difference += static_cast<std::uint64_t>(std::abs(
                    static_cast<int>(karaoke_middle.rgba[i]) -
                    static_cast<int>(karaoke_gpu.rgba[i])));
            }
            require(static_cast<double>(karaoke_difference) / karaoke_middle.rgba.size() < 0.25,
                    "GPU and CPU karaoke clipping should agree");
        }

        const std::string timeline_text =
            "[Script Info]\nPlayResX: 640\nPlayResY: 360\n"
            "[V4+ Styles]\n"
            "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, "
            "BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, "
            "BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
            "Style: Default,Arial,48,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,0,0,0,0,"
            "100,100,0,0,1,2,1,5,20,20,20,1\n"
            "[Events]\n"
            "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
            "Dialogue: 0,0:00:00.00,0:00:01.00,Default,,0,0,0,,{\\pos(320,160)}下\n"
            "Dialogue: 2,0:00:00.50,0:00:01.50,Default,,0,0,0,,"
            "{\\pos(320,200)\\1c&H00FFFF&\\clip(250,130,390,240)}上\n";
        const auto timeline = modass::parse_ass_document(timeline_text);
        require(timeline.events.size() == 2 && timeline.events[1].layer == 2,
                "event layer and timeline should parse");
        const auto active_frame = modass::render_document_frame(timeline, 750.0, render_options);
        bool active_has_ink = false;
        for (std::size_t i = 0; i < active_frame.rgba.size(); i += 4) {
            if (active_frame.rgba[i] != render_options.background.r ||
                active_frame.rgba[i + 1] != render_options.background.g ||
                active_frame.rgba[i + 2] != render_options.background.b) {
                active_has_ink = true;
                break;
            }
        }
        require(active_has_ink, "active timeline events should render");
        if (modass::gpu_backend_available()) {
            auto gpu_frame_options = render_options;
            gpu_frame_options.backend = modass::RenderBackend::D3D11;
            const auto gpu_frame =
                modass::render_document_frame(timeline, 750.0, gpu_frame_options);
            std::uint64_t frame_difference = 0;
            for (std::size_t i = 0; i < active_frame.rgba.size(); ++i) {
                frame_difference += static_cast<std::uint64_t>(std::abs(
                    static_cast<int>(active_frame.rgba[i]) -
                    static_cast<int>(gpu_frame.rgba[i])));
            }
            const double average_frame_difference =
                static_cast<double>(frame_difference) / active_frame.rgba.size();
            require(average_frame_difference < 0.25,
                    "D3D11 timeline output should remain close to the CPU reference");
            require(std::string(modass::last_render_backend_name()) ==
                        "d3d11-hybrid-frame",
                    "D3D11 frame path should report its hybrid composition stage");
        }
        const auto empty_frame = modass::render_document_frame(timeline, 2000.0, render_options);
        bool empty_is_background = true;
        for (std::size_t i = 0; i < empty_frame.rgba.size(); i += 4) {
            if (empty_frame.rgba[i] != render_options.background.r ||
                empty_frame.rgba[i + 1] != render_options.background.g ||
                empty_frame.rgba[i + 2] != render_options.background.b) {
                empty_is_background = false;
                break;
            }
        }
        require(empty_is_background, "inactive timeline should render only the background");
    }
#endif

    std::cout << "all tests passed\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << "test failure: " << error.what() << '\n';
    return 1;
}
