#include "modass/evaluator.hpp"
#include "modass/parser.hpp"
#include "modass/reference_renderer.hpp"
#ifdef MODASS_HAS_TEXT_RENDERER
#include "modass/text_renderer.hpp"
#endif

#include <algorithm>
#include <filesystem>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>

namespace {

std::string read_file(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) throw std::runtime_error("could not open input file");
    std::ostringstream contents;
    contents << stream.rdbuf();
    return contents.str();
}

const char* material_kind(modass::MaterialKind kind) {
    return kind == modass::MaterialKind::QuadGradient ? "gradient" : "solid";
}

void print_material(const char* label, const modass::Material& material) {
    std::cout << "  " << label << " " << material_kind(material.kind) << ": ";
    for (std::size_t i = 0; i < material.corners.size(); ++i) {
        if (i) std::cout << ", ";
        std::cout << modass::to_rgb_hex(material.corners[i]);
    }
    std::cout << '\n';
}

void usage() {
    std::cerr << "Usage:\n"
              << "  modass-inspect inspect <subtitle.ass> [time-ms]\n"
              << "  modass-inspect inspect-active <subtitle.ass> <global-ms>\n"
              << "  modass-inspect preview <subtitle.ass> <output.ppm> [time-ms]\n"
              << "  modass-inspect render <subtitle.ass> <output.ppm> [time-ms] [font-file]\n"
              << "  modass-inspect frame <subtitle.ass> <output.ppm> [global-ms] [font-file]\n"
              << "  modass-inspect gpu-frame <subtitle.ass> <output.ppm> [global-ms] [font-file]\n"
              << "  modass-inspect font-audit <subtitle.ass>\n"
              << "  modass-inspect benchmark <subtitle.ass> [frames] [cpu|gpu|auto] [width height]\n";
}

}  // namespace

int main(int argc, char** argv) try {
    if (argc < 3) {
        usage();
        return 2;
    }
    const std::string command = argv[1];
    const auto document = read_file(argv[2]);
    const auto event = modass::parse_first_dialogue(document);
    if (!event) throw std::runtime_error("no valid Dialogue event found");

    if (command == "inspect") {
        const double time_ms = argc >= 4 ? std::stod(argv[3]) : 0.0;
        std::cout << "duration_ms=" << event->duration_ms
                  << " time_ms=" << time_ms
                  << " opacity=" << std::fixed << std::setprecision(3)
                  << modass::evaluate_event_opacity(*event, time_ms) << '\n';
        for (std::size_t i = 0; i < event->runs.size(); ++i) {
            const auto& run = event->runs[i];
            std::cout << "run[" << i << "] text=" << std::quoted(run.text)
                      << " font=" << std::quoted(run.style.font_name)
                      << " size=" << run.style.font_size
                      << " spacing=" << modass::evaluate_spacing(run.style, time_ms)
                      << " blur=" << run.style.blur
                      << " outline=" << run.style.outline
                      << " shadow=" << run.style.shadow << '\n';
            print_material("primary", run.style.materials[modass::layer_index(modass::Layer::Primary)]);
            print_material("outline", run.style.materials[modass::layer_index(modass::Layer::Outline)]);
            print_material("shadow", run.style.materials[modass::layer_index(modass::Layer::Shadow)]);
        }
        if (!event->unknown_tags.empty()) {
            std::cout << "unknown tags:\n";
            for (const auto& tag : event->unknown_tags) std::cout << "  " << tag << '\n';
        }
        return 0;
    }
    if (command == "inspect-active") {
        if (argc < 4) {
            usage();
            return 2;
        }
        const double global_time_ms = std::stod(argv[3]);
        const auto parsed = modass::parse_ass_document(document);
        std::cout << "global_ms=" << global_time_ms
                  << " play_res=" << parsed.play_res_x << 'x' << parsed.play_res_y
                  << " wrap_style=" << parsed.wrap_style << '\n';
        for (std::size_t index = 0; index < parsed.events.size(); ++index) {
            const auto& dialogue = parsed.events[index];
            if (global_time_ms < dialogue.start_ms || global_time_ms >= dialogue.end_ms) continue;
            const auto& run = dialogue.runs.empty()
                                  ? modass::TextRun{}
                                  : dialogue.runs.front();
            std::cout << "event[" << index << "] style=" << std::quoted(dialogue.style_name)
                      << " layer=" << dialogue.layer
                      << " start_ms=" << dialogue.start_ms
                      << " end_ms=" << dialogue.end_ms
                      << " runs=" << dialogue.runs.size()
                      << " font=" << std::quoted(run.style.font_name)
                      << " size=" << run.style.font_size
                      << " scale=" << run.style.scale_x << 'x' << run.style.scale_y
                      << " align=" << run.style.alignment
                      << " margins=" << run.style.margin_l << ','
                      << run.style.margin_r << ',' << run.style.margin_v
                      << " wrap=" << dialogue.wrap_style
                      << " text=" << std::quoted(run.text.substr(0, 80)) << '\n';
        }
        return 0;
    }
    if (command == "preview") {
        if (argc < 4) {
            usage();
            return 2;
        }
        const double time_ms = argc >= 5 ? std::stod(argv[4]) : 0.0;
        modass::write_material_preview(*event, argv[3], 900, 240, time_ms);
        std::cout << "wrote " << argv[3] << '\n';
        return 0;
    }
#ifdef MODASS_HAS_TEXT_RENDERER
    if (command == "font-audit") {
        const auto parsed = modass::parse_ass_document(document);
        std::map<std::string, std::string> representatives;
        for (const auto& dialogue : parsed.events) {
            for (const auto& run : dialogue.runs) {
                if (run.text != "\n" && !run.text.empty()) {
                    representatives.try_emplace(run.style.font_name, run.text);
                }
            }
        }
        for (const auto& [font, text] : representatives) {
            const auto resolved = modass::resolve_font_for_text(font, text);
            std::cout << std::quoted(font) << " -> "
                      << resolved.path.string() << " face=" << resolved.face_index << '\n';
        }
        return 0;
    }
    if (command == "render") {
        if (argc < 4) {
            usage();
            return 2;
        }
        const auto parsed = modass::parse_ass_document(document);
        modass::TextRenderOptions options;
        options.time_ms = argc >= 5 ? std::stod(argv[4]) : 0.0;
        if (argc >= 6) options.font_file = std::filesystem::path(argv[5]);
        modass::write_text_preview(parsed, 0, argv[3], options);
        std::cout << "wrote " << argv[3] << '\n';
        return 0;
    }
    if (command == "frame") {
        if (argc < 4) {
            usage();
            return 2;
        }
        const auto parsed = modass::parse_ass_document(document);
        const double global_time_ms = argc >= 5 ? std::stod(argv[4]) : 0.0;
        modass::TextRenderOptions options;
        if (argc >= 6) options.font_file = std::filesystem::path(argv[5]);
        modass::write_document_frame(parsed, global_time_ms, argv[3], options);
        std::cout << "wrote " << argv[3] << '\n';
        return 0;
    }
    if (command == "gpu-frame") {
        if (argc < 4) {
            usage();
            return 2;
        }
        const auto parsed = modass::parse_ass_document(document);
        const double global_time_ms = argc >= 5 ? std::stod(argv[4]) : 0.0;
        modass::TextRenderOptions options;
        options.backend = modass::RenderBackend::D3D11;
        if (argc >= 6) options.font_file = std::filesystem::path(argv[5]);
        modass::write_document_frame(parsed, global_time_ms, argv[3], options);
        std::cout << "wrote " << argv[3]
                  << " backend=" << modass::last_render_backend_name() << '\n';
        return 0;
    }
    if (command == "benchmark") {
        const auto parsed = modass::parse_ass_document(document);
        const int frame_count = argc >= 4 ? std::max(1, std::stoi(argv[3])) : 30;
        modass::TextRenderOptions render_options;
        render_options.background = modass::Color{0, 0, 0, 0};
        if (argc >= 5) {
            const std::string backend = argv[4];
            if (backend == "gpu") render_options.backend = modass::RenderBackend::D3D11;
            else if (backend == "auto") render_options.backend = modass::RenderBackend::Auto;
            else if (backend != "cpu") throw std::runtime_error("unknown benchmark backend");
        }
        if (argc >= 7) {
            render_options.width = std::max(1, std::stoi(argv[5]));
            render_options.height = std::max(1, std::stoi(argv[6]));
        }
        modass::clear_text_render_cache();
        const auto begin = std::chrono::steady_clock::now();
        for (int frame = 0; frame < frame_count; ++frame) {
            const double timestamp = frame_count == 1
                                         ? 0.0
                                         : frame * 4999.0 / (frame_count - 1);
            (void)modass::render_document_frame(parsed, timestamp, render_options);
        }
        const auto elapsed = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - begin).count();
        const auto stats = modass::text_render_cache_stats();
        std::cout << "frames=" << frame_count
                  << " total_ms=" << std::fixed << std::setprecision(2) << elapsed
                  << " average_ms=" << elapsed / frame_count << '\n'
                  << "backend=" << modass::last_render_backend_name()
                  << " gpu_available=" << (modass::gpu_backend_available() ? "yes" : "no") << '\n'
                  << "font_hits=" << stats.font_hits
                  << " font_misses=" << stats.font_misses
                  << " shape_hits=" << stats.shape_hits
                  << " shape_misses=" << stats.shape_misses
                  << " raster_hits=" << stats.raster_hits
                  << " raster_misses=" << stats.raster_misses << '\n';
        return 0;
    }
#endif
    usage();
    return 2;
} catch (const std::exception& error) {
    std::cerr << "error: " << error.what() << '\n';
    return 1;
}
