#include "modass/parser.hpp"
#include "modass/text_renderer.hpp"
#include "modass/video_compositor.hpp"

#include <avisynth.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

const AVS_Linkage* AVS_linkage = nullptr;

namespace {

std::filesystem::path script_path(const char* text) {
#ifdef _WIN32
    const auto decode = [text](UINT code_page, DWORD flags) -> std::wstring {
        const int chars = MultiByteToWideChar(code_page, flags, text, -1,
                                               nullptr, 0);
        if (chars <= 0) return {};
        std::wstring result(static_cast<std::size_t>(chars), L'\0');
        MultiByteToWideChar(code_page, flags, text, -1,
                            result.data(), chars);
        result.resize(static_cast<std::size_t>(chars - 1));
        return result;
    };
    auto wide = decode(CP_UTF8, MB_ERR_INVALID_CHARS);
    if (wide.empty()) wide = decode(CP_ACP, 0);
    return std::filesystem::path(wide);
#else
    return std::filesystem::path(text);
#endif
}

std::string read_ass(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) throw std::runtime_error("could not open ASS subtitle file");
    std::ostringstream contents;
    contents << stream.rdbuf();
    auto text = contents.str();
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xef &&
        static_cast<unsigned char>(text[1]) == 0xbb &&
        static_cast<unsigned char>(text[2]) == 0xbf) {
        text.erase(0, 3);
    }
    return text;
}

modass::RenderBackend parse_backend(std::string backend) {
    std::transform(backend.begin(), backend.end(), backend.begin(),
                   [](unsigned char value) { return static_cast<char>(std::tolower(value)); });
    if (backend.empty() || backend == "auto") return modass::RenderBackend::Auto;
    if (backend == "cpu") return modass::RenderBackend::CpuReference;
    if (backend == "gpu" || backend == "d3d11") return modass::RenderBackend::D3D11;
    throw std::runtime_error("backend must be auto, cpu, gpu, or d3d11");
}

modass::YuvMatrix parse_matrix(std::string matrix) {
    std::transform(matrix.begin(), matrix.end(), matrix.begin(),
                   [](unsigned char value) { return static_cast<char>(std::tolower(value)); });
    if (matrix.empty() || matrix == "bt709" || matrix == "rec709" || matrix == "709") {
        return modass::YuvMatrix::Bt709;
    }
    if (matrix == "bt601" || matrix == "rec601" || matrix == "601") {
        return modass::YuvMatrix::Bt601;
    }
    throw std::runtime_error("matrix must be bt709 or bt601");
}

class ModASSAviSynthFilter final : public GenericVideoFilter {
public:
    ModASSAviSynthFilter(PClip clip, std::shared_ptr<const modass::Document> document,
                         modass::RenderBackend backend, modass::YuvMatrix matrix)
        : GenericVideoFilter(clip), document_(std::move(document)), backend_(backend),
          matrix_(matrix) {}

    PVideoFrame __stdcall GetFrame(int n, IScriptEnvironment* env) override {
        try {
            PVideoFrame frame = child->GetFrame(n, env);
            modass::TextRenderOptions options;
            options.width = vi.width;
            options.height = vi.height;
            options.time_ms = static_cast<double>(n) * 1000.0 * vi.fps_denominator /
                              vi.fps_numerator;
            options.background = modass::Color{0, 0, 0, 0};
            options.backend = backend_;
            const auto overlay =
                modass::render_document_frame(*document_, options.time_ms, options);

            env->MakeWritable(&frame);
            if (vi.IsRGB32()) {
                auto* bottom_row = frame->GetWritePtr();
                const auto pitch = frame->GetPitch();
                auto* top_row = bottom_row + static_cast<std::ptrdiff_t>(vi.height - 1) * pitch;
                modass::blend_bgra32(overlay, top_row, -pitch, vi.width, vi.height);
            } else {
                modass::PlanarYuv8View destination;
                destination.y = frame->GetWritePtr(PLANAR_Y);
                destination.u = frame->GetWritePtr(PLANAR_U);
                destination.v = frame->GetWritePtr(PLANAR_V);
                destination.pitch_y = frame->GetPitch(PLANAR_Y);
                destination.pitch_u = frame->GetPitch(PLANAR_U);
                destination.pitch_v = frame->GetPitch(PLANAR_V);
                destination.width = vi.width;
                destination.height = vi.height;
                destination.chroma_shift_x = vi.GetPlaneWidthSubsampling(PLANAR_U);
                destination.chroma_shift_y = vi.GetPlaneHeightSubsampling(PLANAR_U);
                modass::blend_yuv_planar8(overlay, destination, matrix_);
            }
            return frame;
        } catch (const std::exception& error) {
            env->ThrowError("ModASS: %s", error.what());
            return {};
        }
    }

    int __stdcall SetCacheHints(int cache_hints, int frame_range) override {
        (void)frame_range;
        return cache_hints == CACHE_GET_MTMODE ? MT_NICE_FILTER : 0;
    }

private:
    std::shared_ptr<const modass::Document> document_;
    modass::RenderBackend backend_;
    modass::YuvMatrix matrix_;
};

AVSValue __cdecl create_modass(AVSValue args, void*, IScriptEnvironment* env) {
    try {
        const PClip clip = args[0].AsClip();
        const auto& vi = clip->GetVideoInfo();
        const bool planar_yuv8 = vi.IsPlanar() && vi.IsYUV() && !vi.IsY() &&
                                 !vi.IsPlanarRGB() && !vi.IsPlanarRGBA() &&
                                 vi.BitsPerComponent() == 8;
        if (!vi.IsRGB32() && !planar_yuv8) {
            env->ThrowError("ModASS: input must be RGB32 or planar 8-bit YUV");
        }
        if (!vi.fps_numerator || !vi.fps_denominator) {
            env->ThrowError("ModASS: clip has an invalid frame rate");
        }
        const auto document = std::make_shared<modass::Document>(
            modass::parse_ass_document(read_ass(script_path(args[1].AsString()))));
        const auto backend = parse_backend(args[2].AsString("auto"));
        const auto matrix = parse_matrix(args[3].AsString("bt709"));
        return new ModASSAviSynthFilter(clip, document, backend, matrix);
    } catch (const AvisynthError&) {
        throw;
    } catch (const std::exception& error) {
        env->ThrowError("ModASS: %s", error.what());
        return {};
    }
}

}  // namespace

extern "C" __declspec(dllexport) const char* __stdcall AvisynthPluginInit3(
    IScriptEnvironment* env, const AVS_Linkage* const vectors) {
    AVS_linkage = vectors;
    env->AddFunction("ModASS", "c[subtitle]s[backend]s[matrix]s", create_modass, nullptr);
    env->AddFunction("ModASSNG", "c[subtitle]s[backend]s[matrix]s", create_modass, nullptr);
    return "ModASS-NG AviSynth+ subtitle renderer " MODASS_VERSION_TEXT;
}
