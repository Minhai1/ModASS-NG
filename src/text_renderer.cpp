#include "modass/text_renderer.hpp"

#include "modass/evaluator.hpp"
#include "gpu_compositor.hpp"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_GLYPH_H
#include FT_STROKER_H
#include FT_SYNTHESIS_H
#include <hb-ft.h>
#include <hb.h>
#include <fribidi/fribidi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace modass {
namespace {

using Mask = std::vector<std::uint8_t>;

struct FontLocation {
    std::filesystem::path path;
    long face_index = 0;
};

thread_local TextRenderCacheStats render_cache_stats;
thread_local std::unordered_map<std::string, FontLocation> font_resolution_cache;
thread_local std::unordered_map<std::string, double> font_cell_to_em_scale_cache;
thread_local const char* last_backend_name = "cpu-reference";

// VSFilterMod keeps the GDI text-cell size for layout while its visible glyph
// outlines are smaller than a FreeType EM created directly from the ASS size.
// Keep the outline compatibility factor in one place so HarfBuzz shaping and
// FreeType rasterization always use identical outline metrics.
constexpr double kAssFontSizeCompatibilityScale = 0.70;

class FreeTypeLibrary {
public:
    FreeTypeLibrary() {
        if (FT_Init_FreeType(&library_) != 0) throw std::runtime_error("FreeType initialization failed");
    }
    ~FreeTypeLibrary() { FT_Done_FreeType(library_); }
    FreeTypeLibrary(const FreeTypeLibrary&) = delete;
    FreeTypeLibrary& operator=(const FreeTypeLibrary&) = delete;
    operator FT_Library() const { return library_; }

private:
    FT_Library library_ = nullptr;
};

struct FaceDeleter {
    void operator()(std::remove_pointer_t<FT_Face>* face) const {
        if (face) FT_Done_Face(face);
    }
};
using FacePtr = std::unique_ptr<std::remove_pointer_t<FT_Face>, FaceDeleter>;

FacePtr load_face(FT_Library library, const std::filesystem::path& path,
                  long face_index = 0) {
    FT_Face raw = nullptr;
#ifdef _WIN32
    const auto native_utf8 = path.u8string();
    const std::string utf8(reinterpret_cast<const char*>(native_utf8.data()), native_utf8.size());
#else
    const std::string utf8 = path.string();
#endif
    if (FT_New_Face(library, utf8.c_str(), face_index, &raw) != 0) {
        throw std::runtime_error("could not load font: " + path.string());
    }
    FT_Select_Charmap(raw, FT_ENCODING_UNICODE);
    return FacePtr(raw);
}

double gdi_cell_to_em_scale(FT_Library library, const std::filesystem::path& path,
                            long face_index) {
    const std::string key = path.string() + '#' + std::to_string(face_index);
    if (const auto cached = font_cell_to_em_scale_cache.find(key);
        cached != font_cell_to_em_scale_cache.end()) {
        return cached->second;
    }
    double scale = 1.0;
    try {
        const auto face = load_face(library, path, face_index);
        const double cell_units = static_cast<double>(face->ascender) -
                                  static_cast<double>(face->descender);
        if (face->units_per_EM > 0 && cell_units > 0.0) {
            // VSFilter creates a positive-height GDI font, where the requested
            // ASS size is the text cell (ascent + descent), not FreeType's EM.
            scale = static_cast<double>(face->units_per_EM) / cell_units;
        }
    } catch (...) {
    }
    font_cell_to_em_scale_cache.insert_or_assign(key, scale);
    return scale;
}

int ass_font_pixel_size(FT_Library library, const std::filesystem::path& path,
                        long face_index, double requested_cell_height) {
    return std::max(1, static_cast<int>(std::lround(
        requested_cell_height * kAssFontSizeCompatibilityScale *
        gdi_cell_to_em_scale(library, path, face_index))));
}

std::vector<std::uint32_t> decode_utf8(std::string_view text) {
    std::vector<std::uint32_t> result;
    for (std::size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i]);
        std::uint32_t value = 0xfffdU;
        std::size_t count = 1;
        if (lead < 0x80U) {
            value = lead;
        } else if ((lead & 0xe0U) == 0xc0U && i + 1 < text.size()) {
            value = lead & 0x1fU;
            count = 2;
        } else if ((lead & 0xf0U) == 0xe0U && i + 2 < text.size()) {
            value = lead & 0x0fU;
            count = 3;
        } else if ((lead & 0xf8U) == 0xf0U && i + 3 < text.size()) {
            value = lead & 0x07U;
            count = 4;
        }
        bool valid = lead < 0x80U || count > 1;
        for (std::size_t j = 1; j < count && valid; ++j) {
            const auto continuation = static_cast<unsigned char>(text[i + j]);
            valid = (continuation & 0xc0U) == 0x80U;
            value = (value << 6U) | (continuation & 0x3fU);
        }
        if (!valid) {
            value = 0xfffdU;
            count = 1;
        }
        result.push_back(value);
        i += count;
    }
    return result;
}

std::string normalized_name(std::string_view value) {
    std::string result;
    for (const unsigned char ch : value) {
        if (ch >= 0x80U) {
            result.push_back(static_cast<char>(ch));
        } else if (std::isalnum(ch)) {
            result.push_back(static_cast<char>(std::tolower(ch)));
        }
    }
    return result;
}

std::string face_name(FT_Face face) {
    std::string name = face->family_name ? face->family_name : "";
    if (face->style_name && *face->style_name) {
        name.push_back(' ');
        name.append(face->style_name);
    }
    return normalized_name(name);
}

FontLocation select_face(FT_Library library, const std::filesystem::path& path,
                         std::string_view requested) {
    const std::string requested_key = normalized_name(requested);
    auto first = load_face(library, path);
    const long face_count = std::max<long>(1, first->num_faces);
    long best_index = 0;
    std::size_t best_score = 0;
    for (long index = 0; index < face_count; ++index) {
        try {
            auto face = index == 0 ? std::move(first) : load_face(library, path, index);
            const std::string candidate = face_name(face.get());
            const char* postscript = FT_Get_Postscript_Name(face.get());
            const std::string postscript_key = postscript ? normalized_name(postscript) : "";
            std::size_t score = 0;
            if (!requested_key.empty() && candidate == requested_key) score = 4;
            else if (!requested_key.empty() && postscript_key == requested_key) score = 3;
            else if (!requested_key.empty() && candidate.find(requested_key) != std::string::npos) score = 2;
            else if (!requested_key.empty() && postscript_key.find(requested_key) != std::string::npos) score = 1;
            if (score > best_score) {
                best_score = score;
                best_index = index;
            }
        } catch (...) {
        }
    }
    return FontLocation{path, best_index};
}

bool face_covers(FT_Library library, const FontLocation& location,
                 std::string_view text) {
    try {
        auto face = load_face(library, location.path, location.face_index);
        for (const auto codepoint : decode_utf8(text)) {
            if (codepoint > 0x20U && FT_Get_Char_Index(face.get(), codepoint) == 0) return false;
        }
        return true;
    } catch (...) {
        return false;
    }
}

std::vector<std::filesystem::path> font_roots() {
#ifdef _WIN32
    std::vector<std::filesystem::path> roots{"C:/Windows/Fonts"};
    if (const char* local_app_data = std::getenv("LOCALAPPDATA")) {
        roots.emplace_back(std::filesystem::path(local_app_data) / "Microsoft/Windows/Fonts");
    }
    return roots;
#elif __APPLE__
    return {"/System/Library/Fonts", "/Library/Fonts"};
#else
    return {"/usr/share/fonts", "/usr/local/share/fonts"};
#endif
}

#ifdef _WIN32
std::wstring utf8_to_wide(std::string_view value) {
    if (value.empty()) return {};
    const int chars = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                                          static_cast<int>(value.size()), nullptr, 0);
    if (chars <= 0) return {};
    std::wstring result(static_cast<std::size_t>(chars), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                        static_cast<int>(value.size()), result.data(), chars);
    return result;
}

std::string wide_to_utf8(std::wstring_view value) {
    if (value.empty()) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, value.data(),
                                          static_cast<int>(value.size()), nullptr, 0,
                                          nullptr, nullptr);
    std::string result(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                        result.data(), bytes, nullptr, nullptr);
    return result;
}

std::vector<std::filesystem::path> registered_font_paths(std::string_view requested) {
    std::vector<std::filesystem::path> result;
    const std::string requested_key = normalized_name(requested);
    const auto scan = [&](HKEY root) {
        HKEY key = nullptr;
        if (RegOpenKeyExW(root, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Fonts",
                          0, KEY_READ, &key) != ERROR_SUCCESS) return;
        for (DWORD index = 0;; ++index) {
            std::array<wchar_t, 512> name{};
            std::array<wchar_t, 32768> data{};
            DWORD name_chars = static_cast<DWORD>(name.size());
            DWORD data_bytes = static_cast<DWORD>(data.size() * sizeof(wchar_t));
            DWORD type = 0;
            const LSTATUS status = RegEnumValueW(key, index, name.data(), &name_chars,
                                                 nullptr, &type,
                                                 reinterpret_cast<BYTE*>(data.data()),
                                                 &data_bytes);
            if (status == ERROR_NO_MORE_ITEMS) break;
            if (status != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) continue;
            const std::string registered_name = normalized_name(
                wide_to_utf8(std::wstring_view(name.data(), name_chars)));
            if (!requested_key.empty() && registered_name.find(requested_key) == std::string::npos) {
                continue;
            }
            std::wstring value(data.data());
            if (type == REG_EXPAND_SZ) {
                std::array<wchar_t, 32768> expanded{};
                if (ExpandEnvironmentStringsW(value.c_str(), expanded.data(),
                                              static_cast<DWORD>(expanded.size())) > 0) {
                    value = expanded.data();
                }
            }
            std::filesystem::path path(value);
            if (path.is_relative()) path = std::filesystem::path("C:/Windows/Fonts") / path;
            if (std::filesystem::exists(path)) result.push_back(std::move(path));
        }
        RegCloseKey(key);
    };
    scan(HKEY_CURRENT_USER);
    scan(HKEY_LOCAL_MACHINE);
    return result;
}

struct GdiTextMetrics {
    double width = 0.0;
    double ascent = 0.0;
    double descent = 0.0;
};

std::optional<GdiTextMetrics> gdi_compatible_text_metrics(
    std::string_view text, std::string_view font_name,
    double requested_cell_height, bool bold, bool italic,
    double horizontal_scale) {
    const auto wide_text = utf8_to_wide(text);
    const auto wide_font = utf8_to_wide(font_name);
    if (wide_text.empty() || wide_font.empty()) return std::nullopt;
    const int cell_height = std::max(1, static_cast<int>(std::lround(requested_cell_height)));
    HFONT font = CreateFontW(cell_height, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL,
                             italic ? TRUE : FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                             DEFAULT_PITCH | FF_DONTCARE, wide_font.c_str());
    if (!font) return std::nullopt;
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) {
        DeleteObject(font);
        return std::nullopt;
    }
    const HGDIOBJ old_font = SelectObject(dc, font);
    SIZE extent{};
    TEXTMETRICW metrics{};
    const BOOL measured = GetTextExtentPoint32W(
        dc, wide_text.data(), static_cast<int>(wide_text.size()), &extent);
    const BOOL metrics_read = GetTextMetricsW(dc, &metrics);
    if (old_font) SelectObject(dc, old_font);
    DeleteDC(dc);
    DeleteObject(font);
    if (!measured || !metrics_read) return std::nullopt;
    return GdiTextMetrics{
        static_cast<double>(extent.cx) * horizontal_scale,
        static_cast<double>(metrics.tmAscent),
        static_cast<double>(metrics.tmDescent),
    };
}
#endif

FontLocation resolve_font(FT_Library library, std::string_view requested,
                          std::string_view text,
                          const std::optional<std::filesystem::path>& explicit_font) {
    if (explicit_font) {
        if (!std::filesystem::exists(*explicit_font)) {
            throw std::runtime_error("explicit font file does not exist");
        }
        return FontLocation{*explicit_font, 0};
    }

    const std::string cache_key = std::string(requested) + '\n' + std::string(text);
    if (const auto cached = font_resolution_cache.find(cache_key);
        cached != font_resolution_cache.end() && std::filesystem::exists(cached->second.path)) {
        ++render_cache_stats.font_hits;
        return cached->second;
    }
    ++render_cache_stats.font_misses;
    const auto remember = [&](const FontLocation& location) {
        font_resolution_cache.insert_or_assign(cache_key, location);
        return location;
    };

#ifdef _WIN32
    for (const auto& path : registered_font_paths(requested)) {
        const auto location = select_face(library, path, requested);
        if (face_covers(library, location, text)) return remember(location);
    }
#endif

    const std::string requested_key = normalized_name(requested);
    for (const auto& root : font_roots()) {
        if (!std::filesystem::exists(root)) continue;
        std::error_code error;
        for (std::filesystem::recursive_directory_iterator it(
                 root, std::filesystem::directory_options::skip_permission_denied, error), end;
             it != end; it.increment(error)) {
            if (error || !it->is_regular_file()) continue;
            const auto extension = normalized_name(it->path().extension().string());
            if (extension != "ttf" && extension != "otf" && extension != "ttc") continue;
            try {
                const auto location = select_face(library, it->path(), requested);
                bool name_matches = normalized_name(it->path().stem().string()).find(requested_key) !=
                                    std::string::npos;
                auto face = load_face(library, location.path, location.face_index);
                name_matches = name_matches || face_name(face.get()).find(requested_key) != std::string::npos;
                if (!requested_key.empty() && !name_matches) continue;
                if (face_covers(library, location, text)) return remember(location);
            } catch (...) {
                // Windows' virtual Fonts folder can expose placeholders which are not
                // readable font files. Skip them and continue resolving normally.
            }
        }
    }

    std::vector<std::filesystem::path> direct;
#ifdef _WIN32
    const std::filesystem::path windows_font_root = "C:/Windows/Fonts";
    const std::string direct_requested_key = normalized_name(requested);
    if (direct_requested_key == "arial") direct.push_back(windows_font_root / "arial.ttf");
    if (direct_requested_key == "timesnewroman") direct.push_back(windows_font_root / "times.ttf");
    if (direct_requested_key == "segoeui") direct.push_back(windows_font_root / "segoeui.ttf");
    direct.insert(direct.end(), {
        windows_font_root / "NotoSansJP-VF.ttf", windows_font_root / "NotoSansSC-VF.ttf",
        windows_font_root / "meiryo.ttc", windows_font_root / "msyh.ttc",
        windows_font_root / "arial.ttf"});
#else
    direct = {"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
              "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc"};
#endif
    for (const auto& candidate : direct) {
        if (std::filesystem::exists(candidate)) {
            const auto location = select_face(library, candidate, requested);
            if (face_covers(library, location, text)) return remember(location);
        }
    }
    throw std::runtime_error("no installed font covers text run: " + std::string(text));
}

struct ShapedGlyph {
    std::uint32_t glyph = 0;
    double x_advance = 0.0;
    double x_offset = 0.0;
    double y_offset = 0.0;
};

struct ShapedRun {
    const TextRun* source = nullptr;
    std::filesystem::path font_path;
    long font_face_index = 0;
    std::vector<ShapedGlyph> glyphs;
    double width = 0.0;
    double ascent = 0.0;
    double descent = 0.0;
    double x_start = 0.0;
    double x_end = 0.0;
    double baseline = 0.0;
    std::size_t line = 0;
    std::size_t source_index = 0;
};

struct CachedShape {
    std::filesystem::path font_path;
    long font_face_index = 0;
    std::vector<ShapedGlyph> glyphs;
    double width = 0.0;
    double ascent = 0.0;
    double descent = 0.0;
};

thread_local std::unordered_map<std::string, CachedShape> shape_cache;

struct Utf8Unit {
    std::size_t begin = 0;
    std::size_t end = 0;
    std::uint32_t codepoint = 0xfffdU;
};

std::vector<Utf8Unit> decode_utf8_units(std::string_view text) {
    std::vector<Utf8Unit> result;
    for (std::size_t i = 0; i < text.size();) {
        const std::size_t begin = i;
        const auto lead = static_cast<unsigned char>(text[i]);
        std::uint32_t value = 0xfffdU;
        std::size_t count = 1;
        if (lead < 0x80U) {
            value = lead;
        } else if ((lead & 0xe0U) == 0xc0U && i + 1 < text.size()) {
            value = lead & 0x1fU;
            count = 2;
        } else if ((lead & 0xf0U) == 0xe0U && i + 2 < text.size()) {
            value = lead & 0x0fU;
            count = 3;
        } else if ((lead & 0xf8U) == 0xf0U && i + 3 < text.size()) {
            value = lead & 0x07U;
            count = 4;
        }
        bool valid = lead < 0x80U || count > 1;
        for (std::size_t j = 1; j < count && valid; ++j) {
            const auto continuation = static_cast<unsigned char>(text[i + j]);
            valid = (continuation & 0xc0U) == 0x80U;
            value = (value << 6U) | (continuation & 0x3fU);
        }
        if (!valid) {
            value = 0xfffdU;
            count = 1;
        }
        i += count;
        result.push_back(Utf8Unit{begin, i, value});
    }
    return result;
}

bool is_breakable_space(std::uint32_t codepoint) {
    return codepoint == 0x20U || codepoint == 0x09U || codepoint == 0x3000U ||
           (codepoint >= 0x2000U && codepoint <= 0x200aU);
}

bool is_combining_or_joining_character(std::uint32_t codepoint) {
    return (codepoint >= 0x0300U && codepoint <= 0x036fU) ||
           (codepoint >= 0x1ab0U && codepoint <= 0x1affU) ||
           (codepoint >= 0x1dc0U && codepoint <= 0x1dffU) ||
           (codepoint >= 0x20d0U && codepoint <= 0x20ffU) ||
           (codepoint >= 0xfe00U && codepoint <= 0xfe0fU) ||
           (codepoint >= 0xfe20U && codepoint <= 0xfe2fU) ||
           (codepoint >= 0xe0100U && codepoint <= 0xe01efU) ||
           codepoint == 0x200dU;
}

bool is_rtl_codepoint(std::uint32_t codepoint) {
    return (codepoint >= 0x0590U && codepoint <= 0x08ffU) ||
           (codepoint >= 0xfb1dU && codepoint <= 0xfdffU) ||
           (codepoint >= 0xfe70U && codepoint <= 0xfefcU);
}

struct LayoutFragment {
    TextRun run;
    bool break_before = false;
    std::size_t source_index = 0;
};

std::vector<LayoutFragment> split_wrap_fragments(const TextRun& source) {
    std::vector<LayoutFragment> result;
    const auto units = decode_utf8_units(source.text);
    if (std::any_of(units.begin(), units.end(),
                    [](const Utf8Unit& unit) { return is_rtl_codepoint(unit.codepoint); })) {
        return {LayoutFragment{source, false, 0}};
    }
    std::string current;
    bool current_break_before = false;
    bool current_is_space = false;
    const auto flush = [&]() {
        if (current.empty()) return;
        TextRun run = source;
        run.text = std::move(current);
        result.push_back(LayoutFragment{std::move(run), current_break_before, 0});
        current.clear();
        current_break_before = true;
        current_is_space = false;
    };
    for (const auto& unit : units) {
        const std::string_view bytes = source.text.substr(unit.begin, unit.end - unit.begin);
        if (is_combining_or_joining_character(unit.codepoint)) {
            if (!current.empty()) {
                current.append(bytes);
            } else if (!result.empty()) {
                result.back().run.text.append(bytes);
            } else {
                current.append(bytes);
            }
            continue;
        }
        if (is_breakable_space(unit.codepoint)) {
            if (!current.empty() && !current_is_space) flush();
            if (current.empty()) current_break_before = !result.empty();
            current.append(bytes);
            current_is_space = true;
            continue;
        }
        if (current_is_space) {
            current.append(bytes);
            current_is_space = false;
        } else {
            current.append(bytes);
        }
    }
    flush();
    return result;
}

void remove_leading_breakable_spaces(std::string& text) {
    const auto units = decode_utf8_units(text);
    std::size_t first = 0;
    while (first < units.size() && is_breakable_space(units[first].codepoint)) ++first;
    if (first > 0) {
        const std::size_t byte_offset = first < units.size() ? units[first].begin : text.size();
        text.erase(0, byte_offset);
    }
}

hb_direction_t base_direction(std::string_view text) {
    const auto codepoints = decode_utf8(text);
    std::vector<FriBidiChar> logical(codepoints.begin(), codepoints.end());
    std::vector<FriBidiCharType> types(logical.size());
    if (!logical.empty()) fribidi_get_bidi_types(logical.data(), static_cast<FriBidiStrIndex>(logical.size()), types.data());
    const FriBidiParType direction = types.empty()
                                         ? FRIBIDI_PAR_LTR
                                         : fribidi_get_par_direction(types.data(),
                                                                     static_cast<FriBidiStrIndex>(types.size()));
    return FRIBIDI_IS_RTL(direction) ? HB_DIRECTION_RTL : HB_DIRECTION_LTR;
}

ShapedRun shape_run(FT_Library library, const TextRun& run, double resolution_scale,
                    double time_ms, const std::optional<std::filesystem::path>& explicit_font) {
    ShapedRun result;
    result.source = &run;
    const auto font_location = resolve_font(library, run.style.font_name, run.text, explicit_font);
    result.font_path = font_location.path;
    result.font_face_index = font_location.face_index;
    const double requested_cell_height = run.style.font_size *
                                         run.style.scale_y / 100.0 * resolution_scale;
    const int pixel_size = ass_font_pixel_size(
        library, result.font_path, result.font_face_index, requested_cell_height);
    const double horizontal_scale = run.style.scale_x / std::max(run.style.scale_y, 0.001);
    const double spacing = evaluate_spacing(run.style, time_ms) * resolution_scale;
    std::ostringstream cache_key_stream;
    cache_key_stream << result.font_path.string() << ':' << result.font_face_index
                     << '\n' << run.text << '\n'
                     << pixel_size << ':' << horizontal_scale << ':'
                     << run.style.font_name << ':' << run.style.bold << ':'
                     << run.style.italic << ':' << explicit_font.has_value();
    const std::string cache_key = cache_key_stream.str();
    if (const auto cached = shape_cache.find(cache_key); cached != shape_cache.end()) {
        ++render_cache_stats.shape_hits;
        result.font_path = cached->second.font_path;
        result.font_face_index = cached->second.font_face_index;
        result.glyphs = cached->second.glyphs;
        result.width = cached->second.width;
        result.ascent = cached->second.ascent;
        result.descent = cached->second.descent;
        for (auto& glyph : result.glyphs) glyph.x_advance += spacing;
        result.width += spacing * static_cast<double>(result.glyphs.size());
        return result;
    }
    ++render_cache_stats.shape_misses;

    auto face = load_face(library, result.font_path, result.font_face_index);
    if (FT_Set_Pixel_Sizes(face.get(), 0, static_cast<FT_UInt>(pixel_size)) != 0) {
        throw std::runtime_error("could not set font size");
    }
    result.ascent = face->size->metrics.ascender / 64.0;
    result.descent = -face->size->metrics.descender / 64.0;

    hb_font_t* font = hb_ft_font_create_referenced(face.get());
    hb_buffer_t* buffer = hb_buffer_create();
    hb_buffer_add_utf8(buffer, run.text.data(), static_cast<int>(run.text.size()), 0,
                       static_cast<int>(run.text.size()));
    hb_buffer_set_direction(buffer, base_direction(run.text));
    hb_buffer_guess_segment_properties(buffer);
    hb_shape(font, buffer, nullptr, 0);
    unsigned int count = 0;
    const hb_glyph_info_t* info = hb_buffer_get_glyph_infos(buffer, &count);
    const hb_glyph_position_t* positions = hb_buffer_get_glyph_positions(buffer, &count);
    result.glyphs.reserve(count);
    for (unsigned int i = 0; i < count; ++i) {
        result.glyphs.push_back(ShapedGlyph{
            info[i].codepoint,
            positions[i].x_advance / 64.0 * horizontal_scale,
            positions[i].x_offset / 64.0 * horizontal_scale,
            positions[i].y_offset / 64.0,
        });
        result.width += result.glyphs.back().x_advance;
    }
    hb_buffer_destroy(buffer);
    hb_font_destroy(font);
#ifdef _WIN32
    // VSFilterMod measures every styled/karaoke text run through GDI before
    // positioning it. HarfBuzz advances differ substantially for CJK and
    // Latin in the same font, so retain HarfBuzz shaping but normalize the
    // run's advances to the matching GDI extent on Windows.
    if (!explicit_font && result.width > 0.0) {
        if (const auto gdi_metrics = gdi_compatible_text_metrics(
                run.text, run.style.font_name, requested_cell_height,
                run.style.bold, run.style.italic, horizontal_scale);
            gdi_metrics && gdi_metrics->width > 0.0) {
            const double advance_scale = gdi_metrics->width / result.width;
            for (auto& glyph : result.glyphs) glyph.x_advance *= advance_scale;
            result.width = gdi_metrics->width;
            result.ascent = gdi_metrics->ascent;
            result.descent = gdi_metrics->descent;
        }
    }
#endif
    shape_cache.insert_or_assign(cache_key, CachedShape{
        result.font_path, result.font_face_index, result.glyphs,
        result.width, result.ascent, result.descent});
    for (auto& glyph : result.glyphs) glyph.x_advance += spacing;
    result.width += spacing * static_cast<double>(result.glyphs.size());
    return result;
}

void stamp_bitmap(Mask& mask, int width, int height, const FT_Bitmap& bitmap, int left, int top) {
    for (unsigned int row = 0; row < bitmap.rows; ++row) {
        const int y = top + static_cast<int>(row);
        if (y < 0 || y >= height) continue;
        for (unsigned int column = 0; column < bitmap.width; ++column) {
            const int x = left + static_cast<int>(column);
            if (x < 0 || x >= width) continue;
            const std::uint8_t coverage = bitmap.buffer[row * static_cast<unsigned int>(bitmap.pitch) + column];
            auto& target = mask[static_cast<std::size_t>(y * width + x)];
            target = std::max(target, coverage);
        }
    }
}

Mask gaussian_blur(const Mask& source, int width, int height, double sigma,
                   int content_left, int content_top,
                   int content_right, int content_bottom) {
    if (sigma <= 0.01) return source;
    const int radius = std::max(1, static_cast<int>(std::ceil(sigma * 3.0)));
    std::vector<double> kernel(static_cast<std::size_t>(radius * 2 + 1));
    double weight_sum = 0.0;
    for (int i = -radius; i <= radius; ++i) {
        const double weight = std::exp(-(i * i) / (2.0 * sigma * sigma));
        kernel[static_cast<std::size_t>(i + radius)] = weight;
        weight_sum += weight;
    }
    for (auto& weight : kernel) weight /= weight_sum;

    Mask result(source.size(), 0);
    content_left = std::clamp(content_left, 0, width);
    content_top = std::clamp(content_top, 0, height);
    content_right = std::clamp(content_right, content_left, width);
    content_bottom = std::clamp(content_bottom, content_top, height);
    if (content_left == content_right || content_top == content_bottom) return result;
    const int output_left = std::max(0, content_left - radius);
    const int output_right = std::min(width, content_right + radius);
    const int output_top = std::max(0, content_top - radius);
    const int output_bottom = std::min(height, content_bottom + radius);
    const int horizontal_width = output_right - output_left;
    std::vector<float> horizontal(
        static_cast<std::size_t>(horizontal_width) * (content_bottom - content_top), 0.0F);
    for (int y = content_top; y < content_bottom; ++y) {
        for (int x = output_left; x < output_right; ++x) {
            double value = 0.0;
            for (int offset = -radius; offset <= radius; ++offset) {
                const int sample_x = x + offset;
                if (sample_x < 0 || sample_x >= width) continue;
                value += source[static_cast<std::size_t>(y * width + sample_x)] *
                         kernel[static_cast<std::size_t>(offset + radius)];
            }
            horizontal[static_cast<std::size_t>(
                (y - content_top) * horizontal_width + x - output_left)] =
                static_cast<float>(value);
        }
    }
    for (int x = output_left; x < output_right; ++x) {
        for (int y = output_top; y < output_bottom; ++y) {
            double value = 0.0;
            for (int offset = -radius; offset <= radius; ++offset) {
                const int sample_y = y + offset;
                if (sample_y < content_top || sample_y >= content_bottom) continue;
                value += horizontal[static_cast<std::size_t>(
                             (sample_y - content_top) * horizontal_width +
                             x - output_left)] *
                         kernel[static_cast<std::size_t>(offset + radius)];
            }
            result[static_cast<std::size_t>(y * width + x)] = static_cast<std::uint8_t>(
                std::clamp(static_cast<int>(std::lround(value)), 0, 255));
        }
    }
    return result;
}

Mask shift_mask(const Mask& source, int width, int height, int offset_x, int offset_y,
                int content_left, int content_top, int content_right, int content_bottom) {
    Mask result(source.size(), 0);
    for (int y = std::max(0, content_top); y < std::min(height, content_bottom); ++y) {
        const int target_y = y + offset_y;
        if (target_y < 0 || target_y >= height) continue;
        for (int x = std::max(0, content_left); x < std::min(width, content_right); ++x) {
            const int target_x = x + offset_x;
            if (target_x < 0 || target_x >= width) continue;
            result[static_cast<std::size_t>(target_y * width + target_x)] =
                source[static_cast<std::size_t>(y * width + x)];
        }
    }
    return result;
}

Mask rotate_mask(const Mask& source, int width, int height, double center_x,
                 double center_y, double degrees) {
    if (std::abs(degrees) < 0.0001) return source;
    Mask result(source.size(), 0);
    const double radians = degrees * 3.14159265358979323846 / 180.0;
    const double cosine = std::cos(radians);
    const double sine = std::sin(radians);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const double target_x = x - center_x;
            const double target_y = y - center_y;
            const double source_x = center_x + cosine * target_x + sine * target_y;
            const double source_y = center_y - sine * target_x + cosine * target_y;
            const int x0 = static_cast<int>(std::floor(source_x));
            const int y0 = static_cast<int>(std::floor(source_y));
            if (x0 < 0 || y0 < 0 || x0 + 1 >= width || y0 + 1 >= height) continue;
            const double fx = source_x - x0;
            const double fy = source_y - y0;
            const auto at = [&](int sample_x, int sample_y) {
                return source[static_cast<std::size_t>(sample_y * width + sample_x)];
            };
            const double top = at(x0, y0) * (1.0 - fx) + at(x0 + 1, y0) * fx;
            const double bottom = at(x0, y0 + 1) * (1.0 - fx) + at(x0 + 1, y0 + 1) * fx;
            result[static_cast<std::size_t>(y * width + x)] = static_cast<std::uint8_t>(
                std::clamp(static_cast<int>(std::lround(top * (1.0 - fy) + bottom * fy)), 0, 255));
        }
    }
    return result;
}

struct RasterRun {
    StyleState style;
    KaraokeMode karaoke_mode = KaraokeMode::None;
    double karaoke_start_ms = 0.0;
    double karaoke_duration_ms = 0.0;
    Mask fill;
    Mask outline;
    Mask shadow;
    Mask vector_clip_mask;
    bool vector_clip_inverse = false;
    int left = 0;
    int right = 1;
    int top = 0;
    int bottom = 1;
    int paint_left = 0;
    int paint_top = 0;
    int paint_right = 1;
    int paint_bottom = 1;
};

std::mutex raster_cache_mutex;
std::unordered_map<std::string,
                   std::shared_ptr<const std::vector<RasterRun>>> raster_cache;

using Contour = std::vector<Point>;

bool is_drawing_command(std::string_view token) {
    return token.size() == 1 && std::isalpha(static_cast<unsigned char>(token.front()));
}

std::optional<double> drawing_number(std::string_view token) {
    const std::string value(token);
    char* end = nullptr;
    const double parsed = std::strtod(value.c_str(), &end);
    if (end != value.c_str() + value.size()) return std::nullopt;
    return parsed;
}

std::vector<Contour> parse_drawing(std::string_view drawing, int scale) {
    std::istringstream stream{std::string(drawing)};
    std::vector<std::string> tokens;
    for (std::string token; stream >> token;) tokens.push_back(std::move(token));
    std::vector<Contour> contours;
    char command = 0;
    Point current{};
    const double divisor = std::pow(2.0, std::max(0, scale - 1));
    std::size_t i = 0;
    auto read_point = [&](std::size_t index) -> std::optional<Point> {
        if (index + 1 >= tokens.size() || is_drawing_command(tokens[index]) ||
            is_drawing_command(tokens[index + 1])) {
            return std::nullopt;
        }
        const auto x = drawing_number(tokens[index]);
        const auto y = drawing_number(tokens[index + 1]);
        if (!x || !y) return std::nullopt;
        return Point{*x / divisor, *y / divisor};
    };
    while (i < tokens.size()) {
        if (is_drawing_command(tokens[i])) {
            command = static_cast<char>(std::tolower(static_cast<unsigned char>(tokens[i][0])));
            ++i;
            if (command == 'c' && !contours.empty() && contours.back().size() > 1) {
                contours.back().push_back(contours.back().front());
            }
            continue;
        }
        if (command == 'm' || command == 'n') {
            const auto point = read_point(i);
            if (!point) break;
            contours.emplace_back(Contour{*point});
            current = *point;
            command = 'l';
            i += 2;
        } else if (command == 'l' || command == 'p' || command == 's') {
            const auto point = read_point(i);
            if (!point || contours.empty()) break;
            contours.back().push_back(*point);
            current = *point;
            i += 2;
        } else if (command == 'b') {
            const auto control1 = read_point(i);
            const auto control2 = read_point(i + 2);
            const auto target = read_point(i + 4);
            if (!control1 || !control2 || !target || contours.empty()) break;
            const Point start = current;
            constexpr int subdivisions = 16;
            for (int step = 1; step <= subdivisions; ++step) {
                const double t = static_cast<double>(step) / subdivisions;
                const double inverse = 1.0 - t;
                const double a = inverse * inverse * inverse;
                const double b = 3.0 * inverse * inverse * t;
                const double c = 3.0 * inverse * t * t;
                const double d = t * t * t;
                contours.back().push_back(Point{
                    a * start.x + b * control1->x + c * control2->x + d * target->x,
                    a * start.y + b * control1->y + c * control2->y + d * target->y,
                });
            }
            current = *target;
            i += 6;
        } else {
            ++i;
        }
    }
    return contours;
}

bool point_in_contours(const std::vector<Contour>& contours, double x, double y) {
    bool inside = false;
    for (const auto& contour : contours) {
        if (contour.size() < 3) continue;
        for (std::size_t i = 0, j = contour.size() - 1; i < contour.size(); j = i++) {
            const Point& a = contour[i];
            const Point& b = contour[j];
            const bool crosses = (a.y > y) != (b.y > y);
            if (crosses && x < (b.x - a.x) * (y - a.y) / (b.y - a.y) + a.x) inside = !inside;
        }
    }
    return inside;
}

Mask rasterize_vector_clip(const VectorClip& clip, int width, int height,
                           double coordinate_scale_x, double coordinate_scale_y) {
    const auto contours = parse_drawing(clip.drawing, clip.scale);
    Mask result(static_cast<std::size_t>(width * height), 0);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            if (point_in_contours(contours, (x + 0.5) / coordinate_scale_x,
                                  (y + 0.5) / coordinate_scale_y)) {
                result[static_cast<std::size_t>(y * width + x)] = 255;
            }
        }
    }
    return result;
}

void blend_material(Image& image, const Mask& mask, const Material& material,
                    const RasterRun& bounds, double event_opacity,
                    double coordinate_scale_x, double coordinate_scale_y,
                    std::optional<detail::PixelHorizontalClip> horizontal_clip = std::nullopt) {
    for (int y = bounds.paint_top; y < bounds.paint_bottom; ++y) {
        const double v = static_cast<double>(y - bounds.top) /
                         std::max(1, bounds.bottom - bounds.top);
        int paint_left = bounds.paint_left;
        int paint_right = bounds.paint_right;
        if (horizontal_clip) {
            paint_left = std::max(paint_left, static_cast<int>(std::ceil(horizontal_clip->left)));
            paint_right = std::min(paint_right, static_cast<int>(std::ceil(horizontal_clip->right)));
        }
        for (int x = paint_left; x < paint_right; ++x) {
            const std::uint8_t coverage = mask[static_cast<std::size_t>(y * image.width + x)];
            if (coverage == 0) continue;
            if (bounds.style.clip) {
                const auto& clip = *bounds.style.clip;
                const double script_x = x / coordinate_scale_x;
                const double script_y = y / coordinate_scale_y;
                const bool inside = script_x >= std::min(clip.left, clip.right) &&
                                    script_x <= std::max(clip.left, clip.right) &&
                                    script_y >= std::min(clip.top, clip.bottom) &&
                                    script_y <= std::max(clip.top, clip.bottom);
                if (inside == clip.inverse) continue;
            }
            if (!bounds.vector_clip_mask.empty()) {
                const bool inside = bounds.vector_clip_mask[
                                        static_cast<std::size_t>(y * image.width + x)] != 0;
                if (inside == bounds.vector_clip_inverse) continue;
            }
            const double u = static_cast<double>(x - bounds.left) /
                             std::max(1, bounds.right - bounds.left);
            const Color source = material.sample(u, v);
            const double alpha = (coverage / 255.0) * (source.opacity / 255.0) * event_opacity;
            auto* target = &image.rgba[static_cast<std::size_t>((y * image.width + x) * 4)];
            const double target_alpha = target[3] / 255.0;
            const double output_alpha = alpha + target_alpha * (1.0 - alpha);
            if (output_alpha > 0.0) {
                const auto composite_channel = [&](std::uint8_t source_channel,
                                                   std::uint8_t target_channel) {
                    const double value = (source_channel * alpha +
                                          target_channel * target_alpha * (1.0 - alpha)) /
                                         output_alpha;
                    return static_cast<std::uint8_t>(std::clamp(
                        static_cast<int>(std::lround(value)), 0, 255));
                };
                target[0] = composite_channel(source.r, target[0]);
                target[1] = composite_channel(source.g, target[1]);
                target[2] = composite_channel(source.b, target[2]);
            }
            target[3] = static_cast<std::uint8_t>(std::clamp(
                static_cast<int>(std::lround(output_alpha * 255.0)), 0, 255));
        }
    }
}

struct ImageBounds {
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;
};

ImageBounds alpha_bounds(const Image& image) {
    ImageBounds bounds{image.width, image.height, 0, 0};
    for (int y = 0; y < image.height; ++y) {
        for (int x = 0; x < image.width; ++x) {
            if (image.rgba[static_cast<std::size_t>((y * image.width + x) * 4 + 3)] == 0) continue;
            bounds.left = std::min(bounds.left, x);
            bounds.top = std::min(bounds.top, y);
            bounds.right = std::max(bounds.right, x + 1);
            bounds.bottom = std::max(bounds.bottom, y + 1);
        }
    }
    if (bounds.right <= bounds.left || bounds.bottom <= bounds.top) return {};
    return bounds;
}

void composite_image(Image& target, const Image& source, const ImageBounds& bounds,
                     int offset_x = 0, int offset_y = 0) {
    if (target.width != source.width || target.height != source.height) {
        throw std::invalid_argument("image sizes do not match");
    }
    for (int y = bounds.top; y < bounds.bottom; ++y) {
      for (int x = bounds.left; x < bounds.right; ++x) {
        const int target_x = x + offset_x;
        const int target_y = y + offset_y;
        if (target_x < 0 || target_x >= target.width ||
            target_y < 0 || target_y >= target.height) continue;
        const std::size_t source_offset = static_cast<std::size_t>((y * source.width + x) * 4);
        const std::size_t target_offset = static_cast<std::size_t>(
            (target_y * target.width + target_x) * 4);
        const double source_alpha = source.rgba[source_offset + 3] / 255.0;
        if (source_alpha <= 0.0) continue;
        const double target_alpha = target.rgba[target_offset + 3] / 255.0;
        const double output_alpha = source_alpha + target_alpha * (1.0 - source_alpha);
        for (std::size_t channel = 0; channel < 3; ++channel) {
            const double value = (source.rgba[source_offset + channel] * source_alpha +
                                  target.rgba[target_offset + channel] * target_alpha *
                                      (1.0 - source_alpha)) /
                                 output_alpha;
            target.rgba[target_offset + channel] = static_cast<std::uint8_t>(std::clamp(
                static_cast<int>(std::lround(value)), 0, 255));
        }
        target.rgba[target_offset + 3] = static_cast<std::uint8_t>(std::clamp(
            static_cast<int>(std::lround(output_alpha * 255.0)), 0, 255));
      }
    }
}

void write_ppm(const Image& image, const std::filesystem::path& output) {
    std::ofstream stream(output, std::ios::binary);
    if (!stream) throw std::runtime_error("could not open image output");
    stream << "P6\n" << image.width << ' ' << image.height << "\n255\n";
    for (std::size_t i = 0; i < image.rgba.size(); i += 4) {
        stream.put(static_cast<char>(image.rgba[i]));
        stream.put(static_cast<char>(image.rgba[i + 1]));
        stream.put(static_cast<char>(image.rgba[i + 2]));
    }
    if (!stream) throw std::runtime_error("could not write image output");
}

}  // namespace

Image render_event_text(const Document& document, std::size_t event_index,
                        const TextRenderOptions& options) {
    if (event_index >= document.events.size()) throw std::out_of_range("event index is out of range");
    if (options.width <= 0 || options.height <= 0) throw std::invalid_argument("invalid frame size");
    const Event& event = document.events[event_index];
    const double coordinate_scale_x = static_cast<double>(options.width) /
                                      std::max(document.play_res_x, 1);
    const double coordinate_scale_y = static_cast<double>(options.height) /
                                      std::max(document.play_res_y, 1);
    const double resolution_scale = coordinate_scale_y;
    FreeTypeLibrary library;
    const StyleState& anchor = event.runs.empty() ? document.styles.at("Default")
                                                  : event.runs.front().style;
    struct LineLayout {
        double width = 0.0;
        double ascent = 0.0;
        double descent = 0.0;
    };
    std::vector<std::vector<LayoutFragment>> paragraphs(1);
    for (std::size_t source_index = 0; source_index < event.runs.size(); ++source_index) {
        const auto& run = event.runs[source_index];
        if (run.text == "\n") {
            if (!run.soft_line_break || event.wrap_style == 2) {
                paragraphs.emplace_back();
            } else {
                TextRun space = run;
                space.text = " ";
                space.soft_line_break = false;
                auto fragments = split_wrap_fragments(space);
                for (auto& fragment : fragments) fragment.source_index = source_index;
                paragraphs.back().insert(paragraphs.back().end(),
                                         std::make_move_iterator(fragments.begin()),
                                         std::make_move_iterator(fragments.end()));
            }
            continue;
        }
        auto fragments = split_wrap_fragments(run);
        for (auto& fragment : fragments) fragment.source_index = source_index;
        if (!paragraphs.back().empty() && !fragments.empty()) {
            const auto units = decode_utf8_units(fragments.front().run.text);
            if (!units.empty() && is_breakable_space(units.front().codepoint)) {
                fragments.front().break_before = true;
            }
        }
        paragraphs.back().insert(paragraphs.back().end(),
                                 std::make_move_iterator(fragments.begin()),
                                 std::make_move_iterator(fragments.end()));
    }

    std::vector<ShapedRun> shaped;
    std::vector<LineLayout> lines(1);
    std::size_t current_line = 0;
    const double max_line_width = std::max(
        1.0, options.width -
                 (anchor.margin_l + anchor.margin_r) * coordinate_scale_x);
    for (std::size_t paragraph_index = 0; paragraph_index < paragraphs.size();
         ++paragraph_index) {
        auto& paragraph = paragraphs[paragraph_index];
        std::vector<ShapedRun> paragraph_shapes;
        paragraph_shapes.reserve(paragraph.size());
        double paragraph_width = 0.0;
        for (auto& fragment : paragraph) {
            auto run = shape_run(library, fragment.run, resolution_scale,
                                 options.time_ms, options.font_file);
            paragraph_width += run.width;
            paragraph_shapes.push_back(std::move(run));
        }

        const int wrap_style = event.wrap_style;
        double wrap_limit = max_line_width;
        if (wrap_style == 0 || wrap_style == 3) {
            const double minimum_width = paragraph_width /
                (std::floor(std::abs(paragraph_width) / max_line_width) + 1.0);
            double measured_width = 0.0;
            double last_width = 0.0;
            for (const auto& run : paragraph_shapes) {
                if (measured_width >= minimum_width) break;
                last_width = run.width;
                if (std::abs(measured_width + last_width) < std::abs(max_line_width)) {
                    measured_width += last_width;
                }
            }
            if (wrap_style == 3 && measured_width < paragraph_width &&
                paragraph_width - measured_width + last_width < max_line_width) {
                measured_width -= last_width;
            }
            if (measured_width > 0.0) wrap_limit = measured_width;
        }

        for (std::size_t fragment_index = 0; fragment_index < paragraph.size();
             ++fragment_index) {
            auto& fragment = paragraph[fragment_index];
            auto shaped_run = std::move(paragraph_shapes[fragment_index]);
            const bool automatic_wrap = wrap_style != 2 &&
                                        lines[current_line].width > 0.0 &&
                                        fragment.break_before &&
                                        lines[current_line].width + shaped_run.width > wrap_limit;
            if (automatic_wrap) {
                ++current_line;
                lines.emplace_back();
                remove_leading_breakable_spaces(fragment.run.text);
                if (fragment.run.text.empty()) continue;
                shaped_run = shape_run(library, fragment.run, resolution_scale,
                                       options.time_ms, options.font_file);
            }
            shaped_run.line = current_line;
            shaped_run.source_index = fragment.source_index;
            lines[current_line].width += shaped_run.width;
            lines[current_line].ascent = std::max(lines[current_line].ascent,
                                                  shaped_run.ascent);
            lines[current_line].descent = std::max(lines[current_line].descent,
                                                   shaped_run.descent);
            if (!shaped.empty() && shaped.back().line == shaped_run.line &&
                shaped.back().source_index == shaped_run.source_index &&
                shaped.back().font_path == shaped_run.font_path &&
                shaped.back().font_face_index == shaped_run.font_face_index) {
                auto& previous = shaped.back();
                previous.glyphs.insert(previous.glyphs.end(),
                                       std::make_move_iterator(shaped_run.glyphs.begin()),
                                       std::make_move_iterator(shaped_run.glyphs.end()));
                previous.width += shaped_run.width;
                previous.ascent = std::max(previous.ascent, shaped_run.ascent);
                previous.descent = std::max(previous.descent, shaped_run.descent);
            } else {
                shaped.push_back(std::move(shaped_run));
            }
        }
        if (paragraph_index + 1 < paragraphs.size()) {
            ++current_line;
            lines.emplace_back();
        }
    }

    const double fallback_height = std::max(1.0, anchor.font_size * resolution_scale);
    double block_height = 0.0;
    for (auto& line : lines) {
        if (line.ascent + line.descent <= 0.0) {
            line.ascent = fallback_height * 0.8;
            line.descent = fallback_height * 0.2;
        }
        block_height += line.ascent + line.descent;
    }
    const int horizontal = (anchor.alignment - 1) % 3;
    const int vertical = (anchor.alignment - 1) / 3;
    double rotation_center_x = 0.0;
    double rotation_center_y = 0.0;
    const auto explicit_position = evaluate_position(anchor, options.time_ms, event.duration_ms);
    double anchor_x = 0.0;
    double anchor_y = 0.0;
    if (explicit_position) {
        anchor_x = explicit_position->x * coordinate_scale_x;
        anchor_y = explicit_position->y * coordinate_scale_y;
        rotation_center_x = anchor_x;
        rotation_center_y = anchor_y;
    } else {
        if (horizontal == 0) rotation_center_x = anchor.margin_l * coordinate_scale_x;
        if (horizontal == 1) {
            rotation_center_x = (anchor.margin_l * coordinate_scale_x + options.width -
                                 anchor.margin_r * coordinate_scale_x) / 2.0;
        }
        if (horizontal == 2) rotation_center_x = options.width - anchor.margin_r * coordinate_scale_x;
        if (vertical == 0) rotation_center_y = options.height - anchor.margin_v * coordinate_scale_y;
        if (vertical == 1) rotation_center_y = options.height / 2.0;
        if (vertical == 2) rotation_center_y = anchor.margin_v * coordinate_scale_y;
    }

    double block_top = 0.0;
    if (explicit_position) {
        if (vertical == 0) block_top = anchor_y - block_height;
        if (vertical == 1) block_top = anchor_y - block_height / 2.0;
        if (vertical == 2) block_top = anchor_y;
    } else {
        if (vertical == 0) {
            block_top = options.height - anchor.margin_v * coordinate_scale_y - block_height;
        }
        if (vertical == 1) block_top = (options.height - block_height) / 2.0;
        if (vertical == 2) block_top = anchor.margin_v * coordinate_scale_y;
    }
    std::vector<double> baselines(lines.size());
    double line_top = block_top;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        baselines[i] = line_top + lines[i].ascent;
        line_top += lines[i].ascent + lines[i].descent;
    }
    std::vector<double> line_pens(lines.size());
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (explicit_position) {
            if (horizontal == 0) line_pens[i] = anchor_x;
            if (horizontal == 1) line_pens[i] = anchor_x - lines[i].width / 2.0;
            if (horizontal == 2) line_pens[i] = anchor_x - lines[i].width;
        } else {
            if (horizontal == 0) line_pens[i] = anchor.margin_l * coordinate_scale_x;
            if (horizontal == 1) {
                const double available_left = anchor.margin_l * coordinate_scale_x;
                const double available_right = options.width - anchor.margin_r * coordinate_scale_x;
                line_pens[i] = (available_left + available_right - lines[i].width) / 2.0;
            }
            if (horizontal == 2) {
                line_pens[i] = options.width - anchor.margin_r * coordinate_scale_x -
                               lines[i].width;
            }
        }
    }
    for (auto& run : shaped) {
        run.x_start = line_pens[run.line];
        run.x_end = run.x_start + run.width;
        run.baseline = baselines[run.line];
        line_pens[run.line] = run.x_end;
    }
    if (anchor.origin) {
        rotation_center_x = anchor.origin->x * coordinate_scale_x;
        rotation_center_y = anchor.origin->y * coordinate_scale_y;
    }

    const bool raster_cacheable = std::all_of(event.runs.begin(), event.runs.end(),
        [](const TextRun& run) {
            return !run.style.move && run.style.spacing_animations.empty();
        });
    std::ostringstream raster_key_stream;
    raster_key_stream << &event << ':' << options.width << 'x' << options.height << ':'
                      << (options.font_file ? options.font_file->string() : std::string{});
    for (const auto& run : event.runs) {
        raster_key_stream << '\n' << run.text << ':' << run.style.font_name << ':'
                          << run.style.font_size << ':' << run.style.scale_x << ':'
                          << run.style.scale_y << ':' << run.style.spacing << ':'
                          << run.style.bold << ':' << run.style.italic << ':'
                          << run.style.outline << ':' << run.style.shadow << ':'
                          << run.style.blur << ':' << run.style.alignment << ':'
                          << run.style.margin_l << ':' << run.style.margin_r << ':'
                          << run.style.margin_v << ':' << run.style.rotation_z << ':'
                          << run.style.wrap_style << ':' << run.soft_line_break;
        if (run.style.position) raster_key_stream << ":p" << run.style.position->x << ',' << run.style.position->y;
        if (run.style.origin) raster_key_stream << ":o" << run.style.origin->x << ',' << run.style.origin->y;
        if (run.style.clip) {
            raster_key_stream << ":c" << run.style.clip->left << ',' << run.style.clip->top << ','
                              << run.style.clip->right << ',' << run.style.clip->bottom << ','
                              << run.style.clip->inverse;
        }
        if (run.style.vector_clip) {
            raster_key_stream << ":v" << run.style.vector_clip->scale << ':'
                              << run.style.vector_clip->drawing << ':'
                              << run.style.vector_clip->inverse;
        }
    }
    const std::string raster_key = raster_key_stream.str();
    std::shared_ptr<const std::vector<RasterRun>> raster_result;
    if (raster_cacheable) {
        std::scoped_lock cache_lock(raster_cache_mutex);
        if (const auto cached = raster_cache.find(raster_key); cached != raster_cache.end()) {
            ++render_cache_stats.raster_hits;
            raster_result = cached->second;
        }
    }
    if (!raster_result) {
        ++render_cache_stats.raster_misses;
        auto built_rasters = std::make_shared<std::vector<RasterRun>>();
        auto& rasters = *built_rasters;
        rasters.reserve(shaped.size());
        for (auto& run : shaped) {
        RasterRun raster;
        raster.style = run.source->style;
        raster.karaoke_mode = run.source->karaoke_mode;
        raster.karaoke_start_ms = run.source->karaoke_start_ms;
        raster.karaoke_duration_ms = run.source->karaoke_duration_ms;
        raster.fill.assign(static_cast<std::size_t>(options.width * options.height), 0);
        raster.outline.assign(static_cast<std::size_t>(options.width * options.height), 0);
        if (raster.style.vector_clip) {
            raster.vector_clip_mask = rasterize_vector_clip(
                *raster.style.vector_clip, options.width, options.height,
                coordinate_scale_x, coordinate_scale_y);
            raster.vector_clip_inverse = raster.style.vector_clip->inverse;
        }
        auto face = load_face(library, run.font_path, run.font_face_index);
        const double requested_cell_height = raster.style.font_size *
                                             raster.style.scale_y / 100.0 * resolution_scale;
        const int pixel_size = ass_font_pixel_size(
            library, run.font_path, run.font_face_index, requested_cell_height);
        FT_Set_Pixel_Sizes(face.get(), 0, static_cast<FT_UInt>(pixel_size));
        const double x_stretch = raster.style.scale_x /
                                 std::max(raster.style.scale_y, 0.001);
        FT_Matrix transform{
            static_cast<FT_Fixed>(std::lround(x_stretch * 65536.0)),
            static_cast<FT_Fixed>(raster.style.italic ? std::lround(0.21 * 65536.0) : 0),
            0,
            65536,
        };
        FT_Set_Transform(face.get(), &transform, nullptr);
        const double outline_pixels = std::max(0.0, raster.style.outline * resolution_scale);
        FT_Stroker stroker = nullptr;
        if (outline_pixels > 0.0 && FT_Stroker_New(library, &stroker) == 0) {
            FT_Stroker_Set(stroker,
                           static_cast<FT_Fixed>(std::lround(outline_pixels * 64.0)),
                           FT_STROKER_LINECAP_ROUND,
                           FT_STROKER_LINEJOIN_ROUND,
                           0);
        }
        double glyph_pen = run.x_start;
        for (const auto& glyph : run.glyphs) {
            const bool loaded = FT_Load_Glyph(face.get(), glyph.glyph, FT_LOAD_DEFAULT) == 0;
            if (loaded) {
                if (raster.style.bold) FT_GlyphSlot_Embolden(face->glyph);
            }
            if (loaded && stroker && face->glyph->format == FT_GLYPH_FORMAT_OUTLINE) {
                FT_Glyph outline_glyph = nullptr;
                if (FT_Get_Glyph(face->glyph, &outline_glyph) == 0) {
                    FT_Glyph_StrokeBorder(&outline_glyph, stroker, false, true);
                    if (FT_Glyph_To_Bitmap(&outline_glyph, FT_RENDER_MODE_NORMAL, nullptr, true) == 0) {
                        const auto bitmap_glyph = reinterpret_cast<FT_BitmapGlyph>(outline_glyph);
                        const int outline_left =
                            static_cast<int>(std::lround(glyph_pen + glyph.x_offset)) + bitmap_glyph->left;
                        const int outline_top =
                            static_cast<int>(std::lround(run.baseline - glyph.y_offset)) - bitmap_glyph->top;
                        stamp_bitmap(raster.outline, options.width, options.height,
                                     bitmap_glyph->bitmap, outline_left, outline_top);
                    }
                    FT_Done_Glyph(outline_glyph);
                }
            }
            if (loaded &&
                FT_Render_Glyph(face->glyph, FT_RENDER_MODE_NORMAL) == 0) {
                const int left = static_cast<int>(std::lround(glyph_pen + glyph.x_offset)) +
                                 face->glyph->bitmap_left;
                const int top = static_cast<int>(std::lround(run.baseline - glyph.y_offset)) -
                                 face->glyph->bitmap_top;
                stamp_bitmap(raster.fill, options.width, options.height, face->glyph->bitmap, left, top);
            }
            glyph_pen += glyph.x_advance;
        }
        if (stroker) FT_Stroker_Done(stroker);
        raster.left = static_cast<int>(std::floor(run.x_start));
        raster.right = static_cast<int>(std::ceil(run.x_end));
        raster.top = static_cast<int>(std::floor(run.baseline - run.ascent));
        raster.bottom = static_cast<int>(std::ceil(run.baseline + run.descent));
        const double blur_sigma = std::max(0.0, raster.style.blur * resolution_scale * 0.5);
        Mask shadow_base(raster.fill.size(), 0);
        int content_left = options.width;
        int content_top = options.height;
        int content_right = 0;
        int content_bottom = 0;
        for (int y = 0; y < options.height; ++y) {
            for (int x = 0; x < options.width; ++x) {
                const auto offset = static_cast<std::size_t>(y * options.width + x);
                shadow_base[offset] = std::max(raster.fill[offset], raster.outline[offset]);
                if (shadow_base[offset] == 0) continue;
                content_left = std::min(content_left, x);
                content_top = std::min(content_top, y);
                content_right = std::max(content_right, x + 1);
                content_bottom = std::max(content_bottom, y + 1);
            }
        }
        const int blur_radius = blur_sigma > 0.01
                                    ? std::max(1, static_cast<int>(std::ceil(blur_sigma * 3.0)))
                                    : 0;
        if (blur_sigma > 0.01) {
            raster.fill = gaussian_blur(raster.fill, options.width, options.height, blur_sigma,
                                        content_left, content_top, content_right, content_bottom);
            raster.outline = gaussian_blur(raster.outline, options.width, options.height, blur_sigma,
                                           content_left, content_top, content_right, content_bottom);
            shadow_base = gaussian_blur(shadow_base, options.width, options.height, blur_sigma,
                                        content_left, content_top, content_right, content_bottom);
        }
        if (std::abs(raster.style.rotation_z) > 0.0001) {
            raster.fill = rotate_mask(raster.fill, options.width, options.height,
                                      rotation_center_x, rotation_center_y,
                                      raster.style.rotation_z);
            raster.outline = rotate_mask(raster.outline, options.width, options.height,
                                         rotation_center_x, rotation_center_y,
                                         raster.style.rotation_z);
            shadow_base = rotate_mask(shadow_base, options.width, options.height,
                                      rotation_center_x, rotation_center_y,
                                      raster.style.rotation_z);
        }
        const int shadow_offset = static_cast<int>(std::lround(
            raster.style.shadow * resolution_scale));
        raster.shadow = shift_mask(shadow_base, options.width, options.height,
                                   shadow_offset, shadow_offset,
                                   content_left - blur_radius, content_top - blur_radius,
                                   content_right + blur_radius, content_bottom + blur_radius);
        if (content_right > content_left && content_bottom > content_top) {
            raster.paint_left = std::clamp(
                content_left - blur_radius + std::min(0, shadow_offset), 0, options.width);
            raster.paint_top = std::clamp(
                content_top - blur_radius + std::min(0, shadow_offset), 0, options.height);
            raster.paint_right = std::clamp(
                content_right + blur_radius + std::max(0, shadow_offset),
                raster.paint_left, options.width);
            raster.paint_bottom = std::clamp(
                content_bottom + blur_radius + std::max(0, shadow_offset),
                raster.paint_top, options.height);
        } else {
            raster.paint_left = raster.paint_top =
                raster.paint_right = raster.paint_bottom = 0;
        }
        if (std::abs(raster.style.rotation_z) > 0.0001) {
            raster.paint_left = raster.paint_top = 0;
            raster.paint_right = options.width;
            raster.paint_bottom = options.height;
        }
            rasters.push_back(std::move(raster));
        }
        raster_result = built_rasters;
        if (raster_cacheable) {
            std::scoped_lock cache_lock(raster_cache_mutex);
            if (raster_cache.size() >= 8) raster_cache.clear();
            raster_cache.insert_or_assign(raster_key, std::move(built_rasters));
        }
    }
    const auto& rasters = *raster_result;

    const double opacity = options.event_opacity_override.value_or(
        evaluate_event_opacity(event, options.time_ms));
    struct FillPass {
        Material material;
        std::optional<detail::PixelHorizontalClip> horizontal_clip;
    };
    const auto fill_passes = [&](const RasterRun& run) {
        std::vector<FillPass> passes;
        const auto& primary = run.style.materials[layer_index(Layer::Primary)];
        const auto& secondary = run.style.materials[layer_index(Layer::Secondary)];
        if (run.karaoke_mode == KaraokeMode::None) {
            passes.push_back(FillPass{primary, std::nullopt});
            return passes;
        }
        if (run.karaoke_mode != KaraokeMode::Sweep || run.karaoke_duration_ms <= 0.0) {
            passes.push_back(FillPass{
                options.time_ms >= run.karaoke_start_ms ? primary : secondary,
                std::nullopt});
            return passes;
        }
        const double progress = std::clamp(
            (options.time_ms - run.karaoke_start_ms) / run.karaoke_duration_ms,
            0.0, 1.0);
        if (progress <= 0.0) {
            passes.push_back(FillPass{secondary, std::nullopt});
        } else if (progress >= 1.0) {
            passes.push_back(FillPass{primary, std::nullopt});
        } else {
            const float boundary = static_cast<float>(
                run.left + (run.right - run.left) * progress);
            passes.push_back(FillPass{
                primary, detail::PixelHorizontalClip{static_cast<float>(run.left), boundary}});
            passes.push_back(FillPass{
                secondary, detail::PixelHorizontalClip{boundary, static_cast<float>(run.right)}});
        }
        return passes;
    };
    std::vector<detail::CompositeCommand> commands;
    commands.reserve(rasters.size() * 4);
    const auto append_command = [&](Layer layer, std::size_t run_index,
                                    const Mask& mask, const Material& material,
                                    std::optional<detail::PixelHorizontalClip> horizontal_clip =
                                        std::nullopt) {
        const auto& run = rasters[run_index];
        detail::CompositeCommand command;
        command.mask = &mask;
        command.vector_clip_mask = run.vector_clip_mask.empty()
                                       ? nullptr
                                       : &run.vector_clip_mask;
        command.vector_clip_inverse = run.vector_clip_inverse;
        command.material = material;
        command.left = run.left;
        command.top = run.top;
        command.right = run.right;
        command.bottom = run.bottom;
        command.event_opacity = static_cast<float>(opacity);
        command.cacheable = raster_cacheable;
        command.cache_key = static_cast<std::uint64_t>(std::hash<std::string>{}(raster_key)) ^
                            (static_cast<std::uint64_t>(layer_index(layer) + 1) << 56U) ^
                            static_cast<std::uint64_t>(run_index);
        command.horizontal_clip = horizontal_clip;
        if (run.style.clip) {
            const auto& clip = *run.style.clip;
            command.rectangular_clip = detail::PixelClipRect{
                static_cast<float>(std::min(clip.left, clip.right) * coordinate_scale_x),
                static_cast<float>(std::min(clip.top, clip.bottom) * coordinate_scale_y),
                static_cast<float>(std::max(clip.left, clip.right) * coordinate_scale_x),
                static_cast<float>(std::max(clip.top, clip.bottom) * coordinate_scale_y),
                clip.inverse,
            };
        }
        commands.push_back(std::move(command));
    };
    for (std::size_t i = 0; i < rasters.size(); ++i) {
        append_command(Layer::Shadow, i, rasters[i].shadow,
                       rasters[i].style.materials[layer_index(Layer::Shadow)]);
    }
    for (std::size_t i = 0; i < rasters.size(); ++i) {
        const auto& run = rasters[i];
        if (run.karaoke_mode == KaraokeMode::Outline &&
            options.time_ms < run.karaoke_start_ms) {
            continue;
        }
        append_command(Layer::Outline, i, run.outline,
                       run.style.materials[layer_index(Layer::Outline)]);
    }
    for (std::size_t i = 0; i < rasters.size(); ++i) {
        for (const auto& pass : fill_passes(rasters[i])) {
            append_command(Layer::Primary, i, rasters[i].fill,
                           pass.material, pass.horizontal_clip);
        }
    }

    const bool use_gpu = options.backend == RenderBackend::D3D11 ||
                         (options.backend == RenderBackend::Auto && raster_cacheable);
    if (use_gpu) {
        Image gpu_image;
        std::string gpu_error;
        if (detail::composite_d3d11(options.width, options.height, options.background,
                                    commands, gpu_image, gpu_error)) {
            last_backend_name = "d3d11-compute";
            return gpu_image;
        }
        if (options.backend == RenderBackend::D3D11) {
            throw std::runtime_error("D3D11 compositor failed: " + gpu_error);
        }
        last_backend_name = "cpu-fallback";
    } else {
        last_backend_name = "cpu-reference";
    }

    Image image;
    image.width = options.width;
    image.height = options.height;
    image.rgba.resize(static_cast<std::size_t>(image.width * image.height * 4));
    for (std::size_t i = 0; i < image.rgba.size(); i += 4) {
        image.rgba[i] = options.background.r;
        image.rgba[i + 1] = options.background.g;
        image.rgba[i + 2] = options.background.b;
        image.rgba[i + 3] = options.background.opacity;
    }
    for (const auto& run : rasters) {
        blend_material(image, run.shadow,
                       run.style.materials[layer_index(Layer::Shadow)], run, opacity,
                       coordinate_scale_x, coordinate_scale_y);
    }
    for (const auto& run : rasters) {
        if (run.karaoke_mode == KaraokeMode::Outline &&
            options.time_ms < run.karaoke_start_ms) {
            continue;
        }
        blend_material(image, run.outline,
                       run.style.materials[layer_index(Layer::Outline)], run, opacity,
                       coordinate_scale_x, coordinate_scale_y);
    }
    for (const auto& run : rasters) {
        for (const auto& pass : fill_passes(run)) {
            blend_material(image, run.fill, pass.material, run, opacity,
                           coordinate_scale_x, coordinate_scale_y,
                           pass.horizontal_clip);
        }
    }
    return image;
}

Image render_document_frame(const Document& document, double global_time_ms,
                            const TextRenderOptions& options) {
    std::vector<std::size_t> active;
    for (std::size_t i = 0; i < document.events.size(); ++i) {
        const auto& event = document.events[i];
        if (global_time_ms >= event.start_ms && global_time_ms < event.end_ms) active.push_back(i);
    }
    std::stable_sort(active.begin(), active.end(), [&](std::size_t left, std::size_t right) {
        return document.events[left].layer < document.events[right].layer;
    });
    if (active.size() == 1 && options.background.opacity == 0) {
        TextRenderOptions event_options = options;
        event_options.time_ms = global_time_ms - document.events[active.front()].start_ms;
        return render_event_text(document, active.front(), event_options);
    }

    Image frame;
    frame.width = options.width;
    frame.height = options.height;
    frame.rgba.resize(static_cast<std::size_t>(frame.width * frame.height * 4));
    for (std::size_t i = 0; i < frame.rgba.size(); i += 4) {
        frame.rgba[i] = options.background.r;
        frame.rgba[i + 1] = options.background.g;
        frame.rgba[i + 2] = options.background.b;
        frame.rgba[i + 3] = options.background.opacity;
    }
    struct PlacedImage {
        std::size_t event_index = 0;
        Image image;
        ImageBounds bounds;
        int offset_x = 0;
        int offset_y = 0;
        int collision_extent = 0;
    };
    std::vector<PlacedImage> placed_images;
    placed_images.reserve(active.size());
    const int collision_gap = std::max(
        2, static_cast<int>(std::lround(
               4.0 * options.height / std::max(1, document.play_res_y))));
    for (const auto index : active) {
        TextRenderOptions event_options = options;
        event_options.time_ms = global_time_ms - document.events[index].start_ms;
        event_options.background = Color{0, 0, 0, 0};
        PlacedImage placed;
        placed.event_index = index;
        placed.image = render_event_text(document, index, event_options);
        placed.bounds = alpha_bounds(placed.image);
        const auto& event = document.events[index];
        const auto& anchor = event.runs.empty()
                                 ? document.styles.at("Default")
                                 : event.runs.front().style;
        placed.collision_extent = std::max(
            1, static_cast<int>(std::lround(
                   (anchor.font_size * anchor.scale_y / 100.0 + anchor.outline) *
                   options.height / std::max(1, document.play_res_y))));
        if (!anchor.position && !anchor.move) {
            const int vertical = (anchor.alignment - 1) / 3;
            for (const auto& previous : placed_images) {
                if (document.events[previous.event_index].layer != event.layer) continue;
                const int left = placed.bounds.left + placed.offset_x;
                const int right = placed.bounds.right + placed.offset_x;
                const int top = placed.bounds.top + placed.offset_y;
                const int bottom = placed.bounds.bottom + placed.offset_y;
                const int previous_left = previous.bounds.left + previous.offset_x;
                const int previous_right = previous.bounds.right + previous.offset_x;
                const int previous_top = previous.bounds.top + previous.offset_y;
                const int previous_bottom = previous.bounds.bottom + previous.offset_y;
                if (left >= previous_right || right <= previous_left ||
                    top >= previous_bottom || bottom <= previous_top) {
                    continue;
                }
                if (vertical == 2) {
                    const int desired_top = previous_top + previous.collision_extent +
                                            collision_gap;
                    placed.offset_y += std::max(previous_bottom + collision_gap,
                                                desired_top) - top;
                } else {
                    const int desired_bottom = previous_bottom - previous.collision_extent -
                                               collision_gap;
                    placed.offset_y -= bottom - std::min(previous_top - collision_gap,
                                                         desired_bottom);
                }
            }
        }
        placed_images.push_back(std::move(placed));
    }
    for (const auto& placed : placed_images) {
        composite_image(frame, placed.image, placed.bounds,
                        placed.offset_x, placed.offset_y);
    }
    if (!active.empty() && std::string_view(last_backend_name) == "d3d11-compute") {
        last_backend_name = "d3d11-hybrid-frame";
    }
    return frame;
}

void write_text_preview(const Document& document, std::size_t event_index,
                        const std::filesystem::path& output,
                        const TextRenderOptions& options) {
    write_ppm(render_event_text(document, event_index, options), output);
}

void write_document_frame(const Document& document, double global_time_ms,
                          const std::filesystem::path& output,
                          const TextRenderOptions& options) {
    write_ppm(render_document_frame(document, global_time_ms, options), output);
}

TextRenderCacheStats text_render_cache_stats() {
    return render_cache_stats;
}

void clear_text_render_cache() {
    font_resolution_cache.clear();
    font_cell_to_em_scale_cache.clear();
    shape_cache.clear();
    {
        std::scoped_lock cache_lock(raster_cache_mutex);
        raster_cache.clear();
    }
    render_cache_stats = {};
}

bool gpu_backend_available() {
    return detail::d3d11_compositor_available();
}

const char* last_render_backend_name() {
    return last_backend_name;
}

FontResolution resolve_font_for_text(std::string_view requested, std::string_view text) {
    FreeTypeLibrary library;
    const auto location = resolve_font(library, requested, text, std::nullopt);
    return FontResolution{location.path, location.face_index};
}

}  // namespace modass
