#include "modass/mpc_subrender.hpp"
#include "modass/evaluator.hpp"
#include "modass/parser.hpp"
#include "modass/text_renderer.hpp"

#include <evr.h>
#include <mfidl.h>
#include <vfwmsgs.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <optional>
#include <vector>

EXTERN_C const CLSID CLSID_ModASSSubtitleRenderer = {
    0x12938426, 0x35ff, 0x4889, {0x93, 0xd0, 0xda, 0x6a, 0x3c, 0xc2, 0x20, 0x1f}};

namespace {

HMODULE module_handle = nullptr;
std::atomic<long> live_objects{0};
std::atomic<long> server_locks{0};
std::atomic<ULONGLONG> frame_ids{1};

constexpr wchar_t filter_name[] = L"ModASS-NG Subtitle Renderer";
constexpr wchar_t clsid_text[] = L"{12938426-35FF-4889-93D0-DA6A3CC2201F}";
constexpr wchar_t progid[] = L"ModASSNG.SubtitleRenderer";

bool field_is(LPCSTR actual, const char* expected) {
    return actual && _stricmp(actual, expected) == 0;
}

HRESULT copy_option_string(const wchar_t* source, LPWSTR* value, int* chars) {
    if (!value && !chars) return S_FALSE;
    const auto length = static_cast<int>(std::wcslen(source));
    if (value) {
        *value = static_cast<LPWSTR>(LocalAlloc(LPTR, (length + 1) * sizeof(wchar_t)));
        if (!*value) return E_OUTOFMEMORY;
        std::memcpy(*value, source, (length + 1) * sizeof(wchar_t));
    }
    if (chars) *chars = length;
    return S_OK;
}

std::string read_file(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) throw std::runtime_error("could not open ASS subtitle file");
    std::ostringstream contents;
    contents << stream.rdbuf();
    std::string text = contents.str();
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xef &&
        static_cast<unsigned char>(text[1]) == 0xbb &&
        static_cast<unsigned char>(text[2]) == 0xbf) {
        text.erase(0, 3);
    }
    return text;
}

class TrackedObject {
public:
    TrackedObject() { ++live_objects; }
    virtual ~TrackedObject() { --live_objects; }
};

class EmptyPinEnumerator final : public IEnumPins, private TrackedObject {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (iid == IID_IUnknown || iid == IID_IEnumPins) {
            *object = static_cast<IEnumPins*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG count = --references_;
        if (!count) delete this;
        return count;
    }
    HRESULT STDMETHODCALLTYPE Next(ULONG, IPin**, ULONG* fetched) override {
        if (fetched) *fetched = 0;
        return S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Skip(ULONG) override { return S_FALSE; }
    HRESULT STDMETHODCALLTYPE Reset() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Clone(IEnumPins** result) override {
        if (!result) return E_POINTER;
        *result = new (std::nothrow) EmptyPinEnumerator();
        return *result ? S_OK : E_OUTOFMEMORY;
    }

private:
    std::atomic<ULONG> references_{1};
};

struct SubtitleBitmap {
    ULONGLONG id = 0;
    LONG width = 0;
    LONG height = 0;
    std::vector<std::uint8_t> pixels;
};

struct CachedEventImage {
    modass::Image image;
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;
};

std::shared_ptr<const CachedEventImage> make_cached_event_image(modass::Image image) {
    auto cached = std::make_shared<CachedEventImage>();
    cached->image = std::move(image);
    cached->left = cached->image.width;
    cached->top = cached->image.height;
    for (int y = 0; y < cached->image.height; ++y) {
        for (int x = 0; x < cached->image.width; ++x) {
            if (cached->image.rgba[static_cast<std::size_t>(
                    (y * cached->image.width + x) * 4 + 3)] == 0) {
                continue;
            }
            cached->left = (std::min)(cached->left, x);
            cached->top = (std::min)(cached->top, y);
            cached->right = (std::max)(cached->right, x + 1);
            cached->bottom = (std::max)(cached->bottom, y + 1);
        }
    }
    if (cached->right <= cached->left || cached->bottom <= cached->top) {
        cached->left = cached->top = cached->right = cached->bottom = 0;
    }
    return cached;
}

struct EventImageEntry {
    const modass::Document* document = nullptr;
    std::size_t event_index = 0;
    int width = 0;
    int height = 0;
    std::shared_ptr<const CachedEventImage> image;
};

struct PlacedEventImage {
    std::shared_ptr<const CachedEventImage> cached;
    double opacity = 1.0;
    int offset_x = 0;
    int offset_y = 0;
    int layer = 0;
};

struct EventImageCache {
    std::mutex mutex;
    std::vector<EventImageEntry> entries;
};

struct DynamicFrameState {
    std::mutex mutex;
    std::string scene_key;
    std::shared_ptr<const SubtitleBitmap> bitmap;
};

std::shared_ptr<const CachedEventImage> find_event_image(
    const std::shared_ptr<EventImageCache>& cache, const modass::Document* document,
    std::size_t event_index, int width, int height) {
    std::scoped_lock lock(cache->mutex);
    const auto found = std::find_if(cache->entries.begin(), cache->entries.end(),
        [&](const EventImageEntry& entry) {
            return entry.document == document && entry.event_index == event_index &&
                   entry.width == width && entry.height == height;
        });
    return found == cache->entries.end() ? nullptr : found->image;
}

void store_event_image(const std::shared_ptr<EventImageCache>& cache,
                       EventImageEntry entry) {
    std::scoped_lock lock(cache->mutex);
    const auto found = std::find_if(cache->entries.begin(), cache->entries.end(),
        [&](const EventImageEntry& existing) {
            return existing.document == entry.document &&
                   existing.event_index == entry.event_index &&
                   existing.width == entry.width && existing.height == entry.height;
        });
    if (found != cache->entries.end()) {
        *found = std::move(entry);
        return;
    }
    if (cache->entries.size() >= 8) cache->entries.erase(cache->entries.begin());
    cache->entries.push_back(std::move(entry));
}

std::shared_ptr<const SubtitleBitmap> composite_event_images(
    const std::vector<PlacedEventImage>& events,
    int width, int height) {
    auto bitmap = std::make_shared<SubtitleBitmap>();
    bitmap->id = frame_ids++;
    bitmap->width = width;
    bitmap->height = height;
    bitmap->pixels.assign(static_cast<std::size_t>(width) * height * 4, 0);
    for (const auto& placed : events) {
        const auto& cached = placed.cached;
        const auto& image = cached->image;
        const unsigned opacity_scale = static_cast<unsigned>(std::clamp(
            static_cast<int>(std::lround(placed.opacity * 255.0)), 0, 255));
        for (int y = cached->top; y < cached->bottom; ++y) {
          for (int x = cached->left; x < cached->right; ++x) {
            const int destination_x = x + placed.offset_x;
            const int destination_y = y + placed.offset_y;
            if (destination_x < 0 || destination_x >= width ||
                destination_y < 0 || destination_y >= height) continue;
            const std::size_t source_offset = static_cast<std::size_t>((y * width + x) * 4);
            const std::size_t destination_offset = static_cast<std::size_t>(
                (destination_y * width + destination_x) * 4);
            const unsigned alpha =
                (static_cast<unsigned>(image.rgba[source_offset + 3]) * opacity_scale + 127) / 255;
            if (alpha == 0) continue;
            const unsigned inverse = 255 - alpha;
            auto blend = [&](std::size_t destination_channel, std::size_t source_channel) {
                const unsigned source =
                    static_cast<unsigned>(image.rgba[source_offset + source_channel]) * alpha;
                const unsigned destination =
                    static_cast<unsigned>(bitmap->pixels[destination_offset + destination_channel]) * inverse;
                bitmap->pixels[destination_offset + destination_channel] =
                    static_cast<std::uint8_t>((source + destination + 127) / 255);
            };
            blend(0, 2);
            blend(1, 1);
            blend(2, 0);
            bitmap->pixels[destination_offset + 3] = static_cast<std::uint8_t>(
                alpha + (static_cast<unsigned>(bitmap->pixels[destination_offset + 3]) * inverse + 127) / 255);
          }
        }
    }
    return bitmap;
}

std::shared_ptr<const SubtitleBitmap> make_subtitle_bitmap(const modass::Image& image) {
    auto bitmap = std::make_shared<SubtitleBitmap>();
    bitmap->id = frame_ids++;
    bitmap->width = image.width;
    bitmap->height = image.height;
    bitmap->pixels.resize(static_cast<std::size_t>(image.width) * image.height * 4);
    for (std::size_t pixel = 0;
         pixel < static_cast<std::size_t>(image.width) * image.height; ++pixel) {
        const auto source = pixel * 4;
        const auto alpha = image.rgba[source + 3];
        const auto premultiply = [alpha](std::uint8_t channel) {
            return static_cast<std::uint8_t>(
                (static_cast<unsigned>(channel) * alpha + 127) / 255);
        };
        // MPC-HC's SubPic surface uses little-endian AARRGGBB, i.e. BGRA bytes.
        bitmap->pixels[source] = premultiply(image.rgba[source + 2]);
        bitmap->pixels[source + 1] = premultiply(image.rgba[source + 1]);
        bitmap->pixels[source + 2] = premultiply(image.rgba[source]);
        bitmap->pixels[source + 3] = alpha;
    }
    return bitmap;
}

std::optional<std::string> stable_scene_signature(
    const modass::Document& document, const std::vector<std::size_t>& active,
    double global_time_ms) {
    std::ostringstream signature;
    for (const auto index : active) {
        const auto& event = document.events[index];
        const double local_time = global_time_ms - event.start_ms;
        signature << index << ':';
        if (event.fade_in_ms > 0.0 && local_time >= 0.0 &&
            local_time < event.fade_in_ms) {
            return std::nullopt;
        }
        if (event.fade_out_ms > 0.0 && event.duration_ms > 0.0 &&
            local_time >= event.duration_ms - event.fade_out_ms &&
            local_time < event.duration_ms) {
            return std::nullopt;
        }
        signature << 'f';
        for (const auto& run : event.runs) {
            if (run.karaoke_mode != modass::KaraokeMode::None) {
                return std::nullopt;
            }
            if (run.style.move) {
                const auto& move = *run.style.move;
                const double end = move.end_ms > move.start_ms
                                       ? move.end_ms
                                       : event.duration_ms;
                const bool changes = move.from.x != move.to.x || move.from.y != move.to.y;
                if (changes && end > move.start_ms && local_time >= move.start_ms &&
                    local_time < end) {
                    return std::nullopt;
                }
                signature << 'm' << (local_time >= end ? '1' : '0');
            }
            for (const auto& animation : run.style.spacing_animations) {
                const bool changes = animation.from != animation.to;
                if (changes && animation.end_ms > animation.start_ms &&
                    local_time >= animation.start_ms && local_time < animation.end_ms) {
                    return std::nullopt;
                }
                signature << 's' << (local_time >= animation.end_ms ? '1' : '0');
            }
        }
        signature << ';';
    }
    return signature.str();
}

class SubtitleFrame final : public ISubRenderFrame, private TrackedObject {
public:
    SubtitleFrame(const RECT& output_rect, std::shared_ptr<const SubtitleBitmap> bitmap)
        : output_rect_(output_rect), bitmap_(std::move(bitmap)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (iid == IID_IUnknown || iid == __uuidof(ISubRenderFrame)) {
            *object = static_cast<ISubRenderFrame*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG count = --references_;
        if (!count) delete this;
        return count;
    }
    HRESULT STDMETHODCALLTYPE GetOutputRect(RECT* rect) override {
        if (!rect) return E_POINTER;
        *rect = output_rect_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetClipRect(RECT* rect) override {
        if (!rect) return E_POINTER;
        *rect = output_rect_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetBitmapCount(int* count) override {
        if (!count) return E_POINTER;
        *count = 1;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetBitmap(int index, ULONGLONG* id, POINT* position,
                                        SIZE* size, LPCVOID* pixels, int* pitch) override {
        if (index != 0) return E_INVALIDARG;
        if (id) *id = bitmap_->id;
        if (position) *position = POINT{output_rect_.left, output_rect_.top};
        if (size) *size = SIZE{bitmap_->width, bitmap_->height};
        if (pixels) *pixels = bitmap_->pixels.data();
        if (pitch) *pitch = bitmap_->width * 4;
        return S_OK;
    }

private:
    std::atomic<ULONG> references_{1};
    RECT output_rect_{};
    std::shared_ptr<const SubtitleBitmap> bitmap_;
};

class ModASSFilter final : public IBaseFilter,
                           public IFileSourceFilter,
                           public ISubRenderProvider,
                           private TrackedObject {
public:
    ~ModASSFilter() override {
        disconnect_consumer();
        if (clock_) clock_->Release();
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (iid == IID_IUnknown || iid == IID_IPersist || iid == IID_IMediaFilter ||
            iid == IID_IBaseFilter) {
            *object = static_cast<IBaseFilter*>(this);
        } else if (iid == IID_IFileSourceFilter) {
            *object = static_cast<IFileSourceFilter*>(this);
        } else if (iid == __uuidof(ISubRenderOptions) || iid == __uuidof(ISubRenderProvider)) {
            *object = static_cast<ISubRenderProvider*>(this);
        } else {
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG count = --references_;
        if (!count) delete this;
        return count;
    }

    HRESULT STDMETHODCALLTYPE GetClassID(CLSID* clsid) override {
        if (!clsid) return E_POINTER;
        *clsid = CLSID_ModASSSubtitleRenderer;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Stop() override {
        std::scoped_lock lock(mutex_);
        state_ = State_Stopped;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Pause() override {
        {
            std::scoped_lock lock(mutex_);
            state_ = State_Paused;
        }
        (void)connect_consumer();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Run(REFERENCE_TIME) override {
        {
            std::scoped_lock lock(mutex_);
            state_ = State_Running;
        }
        (void)connect_consumer();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetState(DWORD, FILTER_STATE* state) override {
        if (!state) return E_POINTER;
        std::scoped_lock lock(mutex_);
        *state = state_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetSyncSource(IReferenceClock* clock) override {
        std::scoped_lock lock(mutex_);
        if (clock) clock->AddRef();
        if (clock_) clock_->Release();
        clock_ = clock;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetSyncSource(IReferenceClock** clock) override {
        if (!clock) return E_POINTER;
        std::scoped_lock lock(mutex_);
        *clock = clock_;
        if (*clock) (*clock)->AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EnumPins(IEnumPins** pins) override {
        if (!pins) return E_POINTER;
        *pins = new (std::nothrow) EmptyPinEnumerator();
        return *pins ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE FindPin(LPCWSTR, IPin** pin) override {
        if (!pin) return E_POINTER;
        *pin = nullptr;
        return VFW_E_NOT_FOUND;
    }
    HRESULT STDMETHODCALLTYPE QueryFilterInfo(FILTER_INFO* info) override {
        if (!info) return E_POINTER;
        std::scoped_lock lock(mutex_);
        wcsncpy_s(info->achName, filter_name, _TRUNCATE);
        info->pGraph = graph_;
        if (info->pGraph) info->pGraph->AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE JoinFilterGraph(IFilterGraph* graph, LPCWSTR name) override {
        if (!graph) disconnect_consumer();
        std::scoped_lock lock(mutex_);
        graph_ = graph;
        graph_name_ = name ? name : filter_name;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryVendorInfo(LPWSTR* vendor) override {
        if (!vendor) return E_POINTER;
        constexpr wchar_t text[] = L"ModASS-NG Project";
        *vendor = static_cast<LPWSTR>(CoTaskMemAlloc(sizeof(text)));
        if (!*vendor) return E_OUTOFMEMORY;
        std::memcpy(*vendor, text, sizeof(text));
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Load(LPCOLESTR file_name, const AM_MEDIA_TYPE*) override {
        if (!file_name || !*file_name) return E_INVALIDARG;
        try {
            auto parsed = std::make_shared<modass::Document>(
                modass::parse_ass_document(read_file(std::filesystem::path(file_name))));
            std::scoped_lock lock(mutex_);
            document_ = std::move(parsed);
            file_path_ = file_name;
            event_image_cache_ = std::make_shared<EventImageCache>();
            dynamic_frame_state_ = std::make_shared<DynamicFrameState>();
            clear_frame_cache_locked();
            return S_OK;
        } catch (...) {
            return E_FAIL;
        }
    }
    HRESULT STDMETHODCALLTYPE GetCurFile(LPOLESTR* file_name, AM_MEDIA_TYPE* media_type) override {
        if (!file_name) return E_POINTER;
        std::wstring path;
        {
            std::scoped_lock lock(mutex_);
            path = file_path_;
        }
        *file_name = static_cast<LPOLESTR>(CoTaskMemAlloc((path.size() + 1) * sizeof(wchar_t)));
        if (!*file_name) return E_OUTOFMEMORY;
        std::memcpy(*file_name, path.c_str(), (path.size() + 1) * sizeof(wchar_t));
        if (media_type) {
            std::memset(media_type, 0, sizeof(*media_type));
            media_type->majortype = MEDIATYPE_Text;
            media_type->subtype = GUID_NULL;
            media_type->formattype = GUID_NULL;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetBool(LPCSTR field, bool* value) override {
        if (!value) return E_POINTER;
        if (field_is(field, "combineBitmaps")) {
            std::scoped_lock lock(mutex_);
            *value = combine_bitmaps_;
        } else if (field_is(field, "isBitmap")) {
            *value = false;
        } else if (field_is(field, "isMovable")) {
            *value = false;
        } else {
            return E_INVALIDARG;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetInt(LPCSTR, int*) override { return E_INVALIDARG; }
    HRESULT STDMETHODCALLTYPE GetSize(LPCSTR, SIZE*) override { return E_INVALIDARG; }
    HRESULT STDMETHODCALLTYPE GetRect(LPCSTR, RECT*) override { return E_INVALIDARG; }
    HRESULT STDMETHODCALLTYPE GetUlonglong(LPCSTR, ULONGLONG*) override { return E_INVALIDARG; }
    HRESULT STDMETHODCALLTYPE GetDouble(LPCSTR, double*) override { return E_INVALIDARG; }
    HRESULT STDMETHODCALLTYPE GetString(LPCSTR field, LPWSTR* value, int* chars) override {
        if (field_is(field, "name")) return copy_option_string(filter_name, value, chars);
        if (field_is(field, "version")) return copy_option_string(MODASS_VERSION, value, chars);
        if (field_is(field, "yuvMatrix")) return copy_option_string(L"None", value, chars);
        if (field_is(field, "outputLevels")) return copy_option_string(L"PC", value, chars);
        return E_INVALIDARG;
    }
    HRESULT STDMETHODCALLTYPE GetBin(LPCSTR, LPVOID*, int*) override { return E_INVALIDARG; }
    HRESULT STDMETHODCALLTYPE SetBool(LPCSTR field, bool value) override {
        if (!field_is(field, "combineBitmaps")) return E_INVALIDARG;
        std::scoped_lock lock(mutex_);
        combine_bitmaps_ = value;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetInt(LPCSTR, int) override { return E_INVALIDARG; }
    HRESULT STDMETHODCALLTYPE SetSize(LPCSTR, SIZE) override { return E_INVALIDARG; }
    HRESULT STDMETHODCALLTYPE SetRect(LPCSTR, RECT) override { return E_INVALIDARG; }
    HRESULT STDMETHODCALLTYPE SetUlonglong(LPCSTR, ULONGLONG) override { return E_INVALIDARG; }
    HRESULT STDMETHODCALLTYPE SetDouble(LPCSTR, double) override { return E_INVALIDARG; }
    HRESULT STDMETHODCALLTYPE SetString(LPCSTR, LPWSTR, int) override { return E_INVALIDARG; }
    HRESULT STDMETHODCALLTYPE SetBin(LPCSTR, LPVOID, int) override { return E_INVALIDARG; }

    HRESULT STDMETHODCALLTYPE RequestFrame(REFERENCE_TIME start, REFERENCE_TIME stop,
                                           LPVOID context) override {
        ISubRenderConsumer* consumer = nullptr;
        std::shared_ptr<modass::Document> document;
        std::shared_ptr<EventImageCache> event_image_cache;
        std::shared_ptr<DynamicFrameState> dynamic_frame_state;
        {
            std::scoped_lock lock(mutex_);
            consumer = consumer_;
            if (consumer) consumer->AddRef();
            document = document_;
            event_image_cache = event_image_cache_;
            dynamic_frame_state = dynamic_frame_state_;
        }
        if (!consumer) return VFW_E_NOT_CONNECTED;

        const double time_ms = static_cast<double>(start) / 10000.0;
        std::vector<std::size_t> active;
        if (document) {
            for (std::size_t index = 0; index < document->events.size(); ++index) {
                const auto& event = document->events[index];
                if (time_ms >= event.start_ms && time_ms < event.end_ms) {
                    active.push_back(index);
                }
            }
        }
        if (active.empty()) {
            const HRESULT result = consumer->DeliverFrame(start, stop, context, nullptr);
            consumer->Release();
            return result;
        }

        RECT output_rect{};
        HRESULT result = consumer->GetRect("videoOutputRect", &output_rect);
        if (FAILED(result) || output_rect.right <= output_rect.left ||
            output_rect.bottom <= output_rect.top) {
            SIZE original{};
            result = consumer->GetSize("originalVideoSize", &original);
            if (FAILED(result) || original.cx <= 0 || original.cy <= 0) {
                consumer->Release();
                return E_FAIL;
            }
            output_rect = RECT{0, 0, original.cx, original.cy};
        }

        try {
            const bool static_geometry = std::all_of(
                active.begin(), active.end(), [&](std::size_t index) {
                    return std::all_of(document->events[index].runs.begin(),
                                       document->events[index].runs.end(),
                        [](const modass::TextRun& run) {
                            return !run.style.move && run.style.spacing_animations.empty() &&
                                   run.karaoke_mode == modass::KaraokeMode::None;
                        });
                });
            // Text subtitles are resolution independent. Render at most at Full HD and
            // let the ISubRenderConsumer scale the declared output rectangle. This
            // avoids allocating and filtering three full-frame masks per run at 4K.
            const int max_render_width = static_geometry ? 1920 : 1280;
            const int max_render_height = static_geometry ? 1080 : 720;
            const int target_width = output_rect.right - output_rect.left;
            const int target_height = output_rect.bottom - output_rect.top;
            const double render_scale = (std::min)(
                1.0, (std::min)(static_cast<double>(max_render_width) / target_width,
                                static_cast<double>(max_render_height) / target_height));
            RECT render_rect{
                0, 0,
                (std::max)(1L, static_cast<LONG>(std::lround(target_width * render_scale))),
                (std::max)(1L, static_cast<LONG>(std::lround(target_height * render_scale)))};
            modass::TextRenderOptions options;
            options.width = render_rect.right;
            options.height = render_rect.bottom;
            options.background = modass::Color{0, 0, 0, 0};
            options.backend = modass::RenderBackend::Auto;
            const auto signature = stable_scene_signature(*document, active, time_ms);
            std::shared_ptr<const SubtitleBitmap> bitmap;
            if (signature) {
                std::scoped_lock lock(mutex_);
                if (cached_document_ == document.get() && cached_width_ == options.width &&
                    cached_height_ == options.height && cached_signature_ == *signature) {
                    bitmap = cached_bitmap_;
                }
            }
            if (!bitmap) {
                if (static_geometry) {
                    auto layered = active;
                    std::stable_sort(layered.begin(), layered.end(),
                        [&](std::size_t left, std::size_t right) {
                            return document->events[left].layer < document->events[right].layer;
                        });
                    std::vector<PlacedEventImage> images;
                    images.reserve(layered.size());
                    const int collision_gap = (std::max)(
                        2, static_cast<int>(std::lround(
                               4.0 * options.height / (std::max)(1, document->play_res_y))));
                    for (const auto index : layered) {
                        auto image = find_event_image(event_image_cache, document.get(), index,
                                                      options.width, options.height);
                        if (!image) {
                            auto event_options = options;
                            event_options.time_ms = time_ms - document->events[index].start_ms;
                            event_options.event_opacity_override = 1.0;
                            image = make_cached_event_image(
                                modass::render_event_text(*document, index, event_options));
                            store_event_image(event_image_cache, EventImageEntry{
                                document.get(), index, options.width, options.height, image});
                        }
                        const double local_time = time_ms - document->events[index].start_ms;
                        const auto& event = document->events[index];
                        const auto& anchor = event.runs.empty()
                                                 ? document->styles.at("Default")
                                                 : event.runs.front().style;
                        PlacedEventImage placed{
                            std::move(image), modass::evaluate_event_opacity(event, local_time),
                            0, 0, event.layer};
                        if (!anchor.position) {
                            const int vertical = (anchor.alignment - 1) / 3;
                            for (const auto& previous : images) {
                                if (previous.layer != placed.layer) continue;
                                const int left = placed.cached->left + placed.offset_x;
                                const int right = placed.cached->right + placed.offset_x;
                                const int top = placed.cached->top + placed.offset_y;
                                const int bottom = placed.cached->bottom + placed.offset_y;
                                const int previous_left = previous.cached->left + previous.offset_x;
                                const int previous_right = previous.cached->right + previous.offset_x;
                                const int previous_top = previous.cached->top + previous.offset_y;
                                const int previous_bottom = previous.cached->bottom + previous.offset_y;
                                const bool horizontal_overlap =
                                    left < previous_right && right > previous_left;
                                const bool vertical_overlap =
                                    top < previous_bottom && bottom > previous_top;
                                if (!horizontal_overlap || !vertical_overlap) continue;
                                if (vertical == 2) {
                                    placed.offset_y += previous_bottom - top + collision_gap;
                                } else {
                                    placed.offset_y -= bottom - previous_top + collision_gap;
                                }
                            }
                        }
                        images.push_back(std::move(placed));
                    }
                    bitmap = composite_event_images(images, options.width, options.height);
                } else {
                    bitmap = request_dynamic_frame(document, dynamic_frame_state,
                                                   active, time_ms, options);
                }
                if (bitmap && signature) {
                    std::scoped_lock lock(mutex_);
                    if (document_ == document) {
                        cached_document_ = document.get();
                        cached_width_ = options.width;
                        cached_height_ = options.height;
                        cached_signature_ = *signature;
                        cached_bitmap_ = bitmap;
                    }
                }
            }
            if (bitmap) {
                auto* frame = new (std::nothrow) SubtitleFrame(render_rect, std::move(bitmap));
                if (!frame) {
                    consumer->Release();
                    return E_OUTOFMEMORY;
                }
                result = consumer->DeliverFrame(start, stop, context, frame);
                frame->Release();
            } else {
                result = consumer->DeliverFrame(start, stop, context, nullptr);
            }
            if (SUCCEEDED(result)) {
                schedule_next_scene_prefetch(document, event_image_cache, time_ms, options);
            }
        } catch (...) {
            result = E_FAIL;
        }
        consumer->Release();
        return result;
    }
    HRESULT STDMETHODCALLTYPE Disconnect() override {
        disconnect_consumer();
        return S_OK;
    }

private:
    std::shared_ptr<const SubtitleBitmap> request_dynamic_frame(
        const std::shared_ptr<modass::Document>& document,
        const std::shared_ptr<DynamicFrameState>& state,
        const std::vector<std::size_t>& active, double time_ms,
        const modass::TextRenderOptions& options) {
        std::ostringstream key_stream;
        key_stream << document.get() << ':' << options.width << 'x' << options.height << ':';
        for (const auto index : active) key_stream << index << ',';
        const std::string scene_key = key_stream.str();
        constexpr double subtitle_frame_ms = 1000.0 / 30.0;
        const auto bucket = static_cast<long long>(std::floor(time_ms / subtitle_frame_ms));
        const double render_time = bucket * subtitle_frame_ms;

        std::shared_ptr<const SubtitleBitmap> current;
        {
            std::scoped_lock state_lock(state->mutex);
            if (state->scene_key == scene_key) current = state->bitmap;
        }
        bool cache_is_empty = false;
        {
            std::scoped_lock state_lock(state->mutex);
            cache_is_empty = !state->bitmap;
        }
        if (!current && cache_is_empty) {
            const auto image = modass::render_document_frame(*document, render_time, options);
            current = make_subtitle_bitmap(image);
            std::scoped_lock state_lock(state->mutex);
            state->scene_key = scene_key;
            state->bitmap = current;
        }

        std::scoped_lock future_lock(dynamic_future_mutex_);
        if (dynamic_future_.valid() &&
            dynamic_future_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            try {
                dynamic_future_.get();
            } catch (...) {
            }
        }
        if (!current) {
            std::scoped_lock state_lock(state->mutex);
            if (state->scene_key == scene_key) current = state->bitmap;
        }
        const bool running = dynamic_future_.valid();
        if (!running && (dynamic_pending_scene_ != scene_key ||
                         dynamic_pending_bucket_ != bucket)) {
            dynamic_pending_scene_ = scene_key;
            dynamic_pending_bucket_ = bucket;
            auto render_options = options;
            dynamic_future_ = std::async(std::launch::async,
                [document, state, scene_key, render_time, render_options]() mutable {
                    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
                    const auto image = modass::render_document_frame(
                        *document, render_time, render_options);
                    auto bitmap = make_subtitle_bitmap(image);
                    std::scoped_lock state_lock(state->mutex);
                    state->scene_key = scene_key;
                    state->bitmap = std::move(bitmap);
                });
        }
        return current;
    }

    void schedule_next_scene_prefetch(const std::shared_ptr<modass::Document>& document,
                                      const std::shared_ptr<EventImageCache>& event_image_cache,
                                      double time_ms,
                                      const modass::TextRenderOptions& options) {
        std::size_t next_index = document->events.size();
        double next_start = std::numeric_limits<double>::infinity();
        for (std::size_t index = 0; index < document->events.size(); ++index) {
            const double start = document->events[index].start_ms;
            if (start > time_ms + 0.01 && start < next_start) {
                next_start = start;
                next_index = index;
            }
        }
        if (next_index == document->events.size()) return;

        std::scoped_lock lock(prefetch_mutex_);
        if (prefetch_future_.valid() &&
            prefetch_future_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return;
        }
        if (prefetch_future_.valid()) {
            try {
                prefetch_future_.get();
            } catch (...) {
            }
        }
        if (last_prefetch_document_ == document.get() &&
            last_prefetch_start_ == next_start &&
            last_prefetch_width_ == options.width &&
            last_prefetch_height_ == options.height) {
            return;
        }
        last_prefetch_document_ = document.get();
        last_prefetch_start_ = next_start;
        last_prefetch_width_ = options.width;
        last_prefetch_height_ = options.height;
        auto prefetch_options = options;
        prefetch_future_ = std::async(std::launch::async,
            [document, event_image_cache, next_start, prefetch_options]() mutable {
                SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
                for (std::size_t index = 0; index < document->events.size(); ++index) {
                    const auto& event = document->events[index];
                    if (std::abs(event.start_ms - next_start) > 0.01) continue;
                    const bool static_geometry = std::all_of(
                        event.runs.begin(), event.runs.end(), [](const modass::TextRun& run) {
                            return !run.style.move && run.style.spacing_animations.empty() &&
                                   run.karaoke_mode == modass::KaraokeMode::None;
                        });
                    if (!static_geometry) continue;
                    auto event_options = prefetch_options;
                    event_options.time_ms = 0.01;
                    event_options.event_opacity_override = 1.0;
                    auto image = make_cached_event_image(
                        modass::render_event_text(*document, index, event_options));
                    store_event_image(event_image_cache, EventImageEntry{
                        document.get(), index, event_options.width,
                        event_options.height, std::move(image)});
                }
            });
    }

    HRESULT connect_consumer() {
        IFilterGraph* graph = nullptr;
        {
            std::scoped_lock lock(mutex_);
            if (consumer_) return S_OK;
            graph = graph_;
            if (graph) graph->AddRef();
        }
        if (!graph) return VFW_E_NOT_IN_GRAPH;

        IEnumFilters* enumerator = nullptr;
        HRESULT result = graph->EnumFilters(&enumerator);
        graph->Release();
        if (FAILED(result)) return result;

        ISubRenderConsumer* best = nullptr;
        ULONG best_merit = 0;
        IBaseFilter* filter = nullptr;
        while (enumerator->Next(1, &filter, nullptr) == S_OK) {
            if (filter != static_cast<IBaseFilter*>(this)) {
                ISubRenderConsumer* candidate = nullptr;
                filter->QueryInterface(__uuidof(ISubRenderConsumer),
                                       reinterpret_cast<void**>(&candidate));
                if (!candidate) {
                    IMFGetService* services = nullptr;
                    if (SUCCEEDED(filter->QueryInterface(IID_PPV_ARGS(&services)))) {
                        services->GetService(MR_VIDEO_RENDER_SERVICE,
                                             __uuidof(ISubRenderConsumer),
                                             reinterpret_cast<void**>(&candidate));
                        services->Release();
                    }
                }
                if (candidate) {
                    ULONG merit = 0;
                    if (FAILED(candidate->GetMerit(&merit))) merit = 1;
                    if (!best || merit > best_merit) {
                        if (best) best->Release();
                        best = candidate;
                        best_merit = merit;
                    } else {
                        candidate->Release();
                    }
                }
            }
            filter->Release();
            filter = nullptr;
        }
        enumerator->Release();
        if (!best) return VFW_E_NOT_FOUND;

        result = best->Connect(static_cast<ISubRenderProvider*>(this));
        if (FAILED(result)) {
            best->Release();
            return result;
        }
        bool installed = false;
        {
            std::scoped_lock lock(mutex_);
            if (!consumer_) {
                consumer_ = best;
                installed = true;
            }
        }
        if (installed) {
            try_load_sidecar();
            return S_OK;
        }
        best->Disconnect();
        best->Release();
        return S_OK;
    }

    void try_load_sidecar() {
        IFilterGraph* graph = nullptr;
        {
            std::scoped_lock lock(mutex_);
            if (document_ || !graph_) return;
            graph = graph_;
            graph->AddRef();
        }
        IEnumFilters* enumerator = nullptr;
        if (FAILED(graph->EnumFilters(&enumerator))) {
            graph->Release();
            return;
        }
        IBaseFilter* filter = nullptr;
        while (enumerator->Next(1, &filter, nullptr) == S_OK) {
            IFileSourceFilter* source = nullptr;
            if (filter != static_cast<IBaseFilter*>(this) &&
                SUCCEEDED(filter->QueryInterface(IID_PPV_ARGS(&source)))) {
                LPOLESTR current = nullptr;
                if (SUCCEEDED(source->GetCurFile(&current, nullptr)) && current && *current) {
                    std::filesystem::path candidate(current);
                    CoTaskMemFree(current);
                    if (_wcsicmp(candidate.extension().c_str(), L".ass") != 0) {
                        candidate.replace_extension(L".ass");
                        if (std::filesystem::exists(candidate) && SUCCEEDED(Load(candidate.c_str(), nullptr))) {
                            source->Release();
                            filter->Release();
                            break;
                        }
                    }
                } else if (current) {
                    CoTaskMemFree(current);
                }
                source->Release();
            }
            filter->Release();
            filter = nullptr;
        }
        enumerator->Release();
        graph->Release();
    }

    void disconnect_consumer() {
        ISubRenderConsumer* consumer = nullptr;
        {
            std::scoped_lock lock(mutex_);
            consumer = consumer_;
            consumer_ = nullptr;
            clear_frame_cache_locked();
        }
        if (consumer) {
            consumer->Disconnect();
            consumer->Release();
        }
    }

    void clear_frame_cache_locked() {
        cached_document_ = nullptr;
        cached_width_ = 0;
        cached_height_ = 0;
        cached_signature_.clear();
        cached_bitmap_.reset();
    }

    std::atomic<ULONG> references_{1};
    std::mutex mutex_;
    FILTER_STATE state_ = State_Stopped;
    IFilterGraph* graph_ = nullptr;  // Graph owns the filter; avoid a reference cycle.
    IReferenceClock* clock_ = nullptr;
    ISubRenderConsumer* consumer_ = nullptr;
    std::wstring graph_name_ = filter_name;
    std::wstring file_path_;
    std::shared_ptr<modass::Document> document_;
    std::shared_ptr<EventImageCache> event_image_cache_ =
        std::make_shared<EventImageCache>();
    std::shared_ptr<DynamicFrameState> dynamic_frame_state_ =
        std::make_shared<DynamicFrameState>();
    const modass::Document* cached_document_ = nullptr;
    int cached_width_ = 0;
    int cached_height_ = 0;
    std::string cached_signature_;
    std::shared_ptr<const SubtitleBitmap> cached_bitmap_;
    std::mutex prefetch_mutex_;
    std::future<void> prefetch_future_;
    const modass::Document* last_prefetch_document_ = nullptr;
    double last_prefetch_start_ = -1.0;
    int last_prefetch_width_ = 0;
    int last_prefetch_height_ = 0;
    std::mutex dynamic_future_mutex_;
    std::future<void> dynamic_future_;
    std::string dynamic_pending_scene_;
    long long dynamic_pending_bucket_ = -1;
    bool combine_bitmaps_ = true;
};

class FilterClassFactory final : public IClassFactory, private TrackedObject {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (iid == IID_IUnknown || iid == IID_IClassFactory) {
            *object = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG count = --references_;
        if (!count) delete this;
        return count;
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID iid, void** object) override {
        if (outer) return CLASS_E_NOAGGREGATION;
        if (!object) return E_POINTER;
        auto* filter = new (std::nothrow) ModASSFilter();
        if (!filter) return E_OUTOFMEMORY;
        const HRESULT result = filter->QueryInterface(iid, object);
        filter->Release();
        return result;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override {
        if (lock) ++server_locks;
        else --server_locks;
        return S_OK;
    }

private:
    std::atomic<ULONG> references_{1};
};

HRESULT set_registry_string(HKEY root, const std::wstring& path,
                            const wchar_t* name, const std::wstring& value) {
    HKEY key = nullptr;
    const LSTATUS opened = RegCreateKeyExW(root, path.c_str(), 0, nullptr, 0,
                                           KEY_WRITE, nullptr, &key, nullptr);
    if (opened != ERROR_SUCCESS) return HRESULT_FROM_WIN32(opened);
    const LSTATUS written = RegSetValueExW(
        key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
        static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return HRESULT_FROM_WIN32(written);
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        module_handle = instance;
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}

STDAPI DllCanUnloadNow() {
    return live_objects == 0 && server_locks == 0 ? S_OK : S_FALSE;
}

STDAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void** object) {
    if (clsid != CLSID_ModASSSubtitleRenderer) return CLASS_E_CLASSNOTAVAILABLE;
    auto* factory = new (std::nothrow) FilterClassFactory();
    if (!factory) return E_OUTOFMEMORY;
    const HRESULT result = factory->QueryInterface(iid, object);
    factory->Release();
    return result;
}

STDAPI DllRegisterServer() {
    wchar_t module_path[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(module_handle, module_path, MAX_PATH);
    if (!length || length == MAX_PATH) return HRESULT_FROM_WIN32(GetLastError());
    const std::wstring clsid_key = std::wstring(L"Software\\Classes\\CLSID\\") + clsid_text;
    HRESULT result = set_registry_string(HKEY_CURRENT_USER, clsid_key, nullptr, filter_name);
    if (FAILED(result)) return result;
    result = set_registry_string(HKEY_CURRENT_USER, clsid_key + L"\\InprocServer32",
                                 nullptr, module_path);
    if (FAILED(result)) return result;
    result = set_registry_string(HKEY_CURRENT_USER, clsid_key + L"\\InprocServer32",
                                 L"ThreadingModel", L"Both");
    if (FAILED(result)) return result;
    result = set_registry_string(HKEY_CURRENT_USER, clsid_key + L"\\ProgID", nullptr, progid);
    if (FAILED(result)) return result;
    result = set_registry_string(HKEY_CURRENT_USER,
                                 std::wstring(L"Software\\Classes\\") + progid,
                                 nullptr, filter_name);
    if (FAILED(result)) return result;
    return set_registry_string(HKEY_CURRENT_USER,
                               std::wstring(L"Software\\Classes\\") + progid + L"\\CLSID",
                               nullptr, clsid_text);
}

STDAPI DllUnregisterServer() {
    const std::wstring clsid_key = std::wstring(L"Software\\Classes\\CLSID\\") + clsid_text;
    LSTATUS result = RegDeleteTreeW(HKEY_CURRENT_USER, clsid_key.c_str());
    if (result != ERROR_SUCCESS && result != ERROR_FILE_NOT_FOUND) {
        return HRESULT_FROM_WIN32(result);
    }
    const std::wstring progid_key = std::wstring(L"Software\\Classes\\") + progid;
    result = RegDeleteTreeW(HKEY_CURRENT_USER, progid_key.c_str());
    return result == ERROR_SUCCESS || result == ERROR_FILE_NOT_FOUND
               ? S_OK
               : HRESULT_FROM_WIN32(result);
}
