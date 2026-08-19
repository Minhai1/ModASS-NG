#include "modass/mpc_subrender.hpp"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>

namespace {

constexpr CLSID filter_clsid = {
    0x12938426, 0x35ff, 0x4889, {0x93, 0xd0, 0xda, 0x6a, 0x3c, 0xc2, 0x20, 0x1f}};

HRESULT copy_string(const wchar_t* text, LPWSTR* value, int* chars) {
    if (!value && !chars) return S_FALSE;
    const int length = static_cast<int>(std::wcslen(text));
    if (value) {
        *value = static_cast<LPWSTR>(LocalAlloc(LPTR, (length + 1) * sizeof(wchar_t)));
        if (!*value) return E_OUTOFMEMORY;
        std::memcpy(*value, text, (length + 1) * sizeof(wchar_t));
    }
    if (chars) *chars = length;
    return S_OK;
}

class EmptyPins final : public IEnumPins {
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
        *result = new (std::nothrow) EmptyPins();
        return *result ? S_OK : E_OUTOFMEMORY;
    }
private:
    std::atomic<ULONG> references_{1};
};

class MockConsumer final : public IBaseFilter, public ISubRenderConsumer {
public:
    ~MockConsumer() {
        if (provider_) provider_->Release();
        if (clock_) clock_->Release();
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (iid == IID_IUnknown || iid == IID_IPersist || iid == IID_IMediaFilter ||
            iid == IID_IBaseFilter) {
            *object = static_cast<IBaseFilter*>(this);
        } else if (iid == __uuidof(ISubRenderOptions) || iid == __uuidof(ISubRenderConsumer)) {
            *object = static_cast<ISubRenderConsumer*>(this);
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
        *clsid = CLSID_NULL;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Stop() override { state_ = State_Stopped; return S_OK; }
    HRESULT STDMETHODCALLTYPE Pause() override { state_ = State_Paused; return S_OK; }
    HRESULT STDMETHODCALLTYPE Run(REFERENCE_TIME) override { state_ = State_Running; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetState(DWORD, FILTER_STATE* state) override {
        if (!state) return E_POINTER;
        *state = state_;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetSyncSource(IReferenceClock* clock) override {
        if (clock) clock->AddRef();
        if (clock_) clock_->Release();
        clock_ = clock;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetSyncSource(IReferenceClock** clock) override {
        if (!clock) return E_POINTER;
        *clock = clock_;
        if (*clock) (*clock)->AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EnumPins(IEnumPins** pins) override {
        if (!pins) return E_POINTER;
        *pins = new (std::nothrow) EmptyPins();
        return *pins ? S_OK : E_OUTOFMEMORY;
    }
    HRESULT STDMETHODCALLTYPE FindPin(LPCWSTR, IPin** pin) override {
        if (!pin) return E_POINTER;
        *pin = nullptr;
        return VFW_E_NOT_FOUND;
    }
    HRESULT STDMETHODCALLTYPE QueryFilterInfo(FILTER_INFO* info) override {
        if (!info) return E_POINTER;
        wcsncpy_s(info->achName, L"ModASS test consumer", _TRUNCATE);
        info->pGraph = graph_;
        if (graph_) graph_->AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE JoinFilterGraph(IFilterGraph* graph, LPCWSTR) override {
        graph_ = graph;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryVendorInfo(LPWSTR*) override { return E_NOTIMPL; }

    HRESULT STDMETHODCALLTYPE GetBool(LPCSTR, bool*) override { return E_INVALIDARG; }
    HRESULT STDMETHODCALLTYPE GetInt(LPCSTR field, int* value) override {
        if (!field || !value) return E_POINTER;
        if (_stricmp(field, "supportedLevels") != 0) return E_INVALIDARG;
        *value = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetSize(LPCSTR field, SIZE* value) override {
        if (!field || !value) return E_POINTER;
        if (_stricmp(field, "originalVideoSize") == 0 ||
            _stricmp(field, "arAdjustedVideoSize") == 0) {
            *value = SIZE{640, 360};
            return S_OK;
        }
        return E_INVALIDARG;
    }
    HRESULT STDMETHODCALLTYPE GetRect(LPCSTR field, RECT* value) override {
        if (!field || !value) return E_POINTER;
        if (_stricmp(field, "videoOutputRect") == 0 ||
            _stricmp(field, "subtitleTargetRect") == 0) {
            *value = RECT{0, 0, 640, 360};
            return S_OK;
        }
        return E_INVALIDARG;
    }
    HRESULT STDMETHODCALLTYPE GetUlonglong(LPCSTR field, ULONGLONG* value) override {
        if (!field || !value) return E_POINTER;
        if (_stricmp(field, "frameRate") != 0) return E_INVALIDARG;
        *value = 416667;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDouble(LPCSTR, double*) override { return E_INVALIDARG; }
    HRESULT STDMETHODCALLTYPE GetString(LPCSTR field, LPWSTR* value, int* chars) override {
        if (!field) return E_POINTER;
        if (_stricmp(field, "name") == 0) return copy_string(L"ModASS test consumer", value, chars);
        if (_stricmp(field, "version") == 0) return copy_string(L"1", value, chars);
        if (_stricmp(field, "yuvMatrix") == 0) return copy_string(L"None", value, chars);
        return E_INVALIDARG;
    }
    HRESULT STDMETHODCALLTYPE GetBin(LPCSTR, LPVOID*, int*) override { return E_INVALIDARG; }
    HRESULT STDMETHODCALLTYPE SetBool(LPCSTR, bool) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetInt(LPCSTR, int) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetSize(LPCSTR, SIZE) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetRect(LPCSTR, RECT) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetUlonglong(LPCSTR, ULONGLONG) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetDouble(LPCSTR, double) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetString(LPCSTR, LPWSTR, int) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetBin(LPCSTR, LPVOID, int) override { return S_OK; }

    HRESULT STDMETHODCALLTYPE GetMerit(ULONG* merit) override {
        if (!merit) return E_POINTER;
        *merit = 0x00040000;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Connect(ISubRenderProvider* provider) override {
        if (!provider) return E_POINTER;
        provider->AddRef();
        if (provider_) provider_->Release();
        provider_ = provider;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Disconnect() override {
        if (provider_) {
            provider_->Release();
            provider_ = nullptr;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DeliverFrame(REFERENCE_TIME, REFERENCE_TIME,
                                           LPVOID, ISubRenderFrame* frame) override {
        received_valid_frame_ = false;
        if (!frame) return S_OK;
        int count = 0;
        RECT output{};
        POINT position{};
        SIZE size{};
        LPCVOID pixels = nullptr;
        int pitch = 0;
        if (FAILED(frame->GetBitmapCount(&count)) || count != 1 ||
            FAILED(frame->GetOutputRect(&output)) ||
            FAILED(frame->GetBitmap(0, nullptr, &position, &size, &pixels, &pitch)) ||
            output.right - output.left != 640 || output.bottom - output.top != 360 ||
            size.cx != 640 || size.cy != 360 || pitch != 640 * 4 || !pixels) {
            return E_FAIL;
        }
        const auto* bytes = static_cast<const std::uint8_t*>(pixels);
        for (int y = 0; y < size.cy && !received_valid_frame_; ++y) {
            for (int x = 0; x < size.cx; ++x) {
                if (bytes[y * pitch + x * 4 + 3] != 0) {
                    received_valid_frame_ = true;
                    break;
                }
            }
        }
        return received_valid_frame_ ? S_OK : E_FAIL;
    }

    ISubRenderProvider* provider() const { return provider_; }
    bool received_valid_frame() const { return received_valid_frame_; }

private:
    std::atomic<ULONG> references_{1};
    FILTER_STATE state_ = State_Stopped;
    IFilterGraph* graph_ = nullptr;
    IReferenceClock* clock_ = nullptr;
    ISubRenderProvider* provider_ = nullptr;
    bool received_valid_frame_ = false;
};

using GetClassObject = HRESULT(STDAPICALLTYPE*)(REFCLSID, REFIID, LPVOID*);

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "usage: mpc-filter-test <filter-dll> <sample-ass>\n";
        return 2;
    }
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 3;
    const auto dll_path = std::filesystem::path(argv[1]);
    const auto ass_path = std::filesystem::path(argv[2]);
    HMODULE module = LoadLibraryW(dll_path.c_str());
    if (!module) return 4;
    std::cerr << "stage=loaded-dll\n";
    const auto get_class = reinterpret_cast<GetClassObject>(GetProcAddress(module, "DllGetClassObject"));
    if (!get_class) return 5;

    IClassFactory* factory = nullptr;
    HRESULT result = get_class(filter_clsid, IID_PPV_ARGS(&factory));
    IBaseFilter* renderer = nullptr;
    if (SUCCEEDED(result)) result = factory->CreateInstance(nullptr, IID_PPV_ARGS(&renderer));
    if (factory) factory->Release();
    IFileSourceFilter* source = nullptr;
    if (SUCCEEDED(result)) result = renderer->QueryInterface(IID_PPV_ARGS(&source));
    if (SUCCEEDED(result)) result = source->Load(ass_path.c_str(), nullptr);
    std::cerr << "stage=loaded-ass hr=0x" << std::hex << result << '\n';

    IGraphBuilder* graph = nullptr;
    if (SUCCEEDED(result)) result = CoCreateInstance(CLSID_FilterGraph, nullptr,
                                                     CLSCTX_INPROC_SERVER,
                                                     IID_PPV_ARGS(&graph));
    auto* consumer = new (std::nothrow) MockConsumer();
    if (!consumer) result = E_OUTOFMEMORY;
    if (SUCCEEDED(result)) result = graph->AddFilter(consumer, L"Mock subtitle consumer");
    std::cerr << "stage=added-consumer hr=0x" << std::hex << result << '\n';
    if (SUCCEEDED(result)) result = graph->AddFilter(renderer, L"ModASS-NG");
    std::cerr << "stage=added-renderer hr=0x" << std::hex << result << '\n';
    if (SUCCEEDED(result)) result = renderer->Pause();
    std::cerr << "stage=paused hr=0x" << std::hex << result << '\n';
    if (SUCCEEDED(result) && !consumer->provider()) result = E_NOINTERFACE;
    if (SUCCEEDED(result)) {
        std::cerr << "stage=requesting-frame\n";
        result = consumer->provider()->RequestFrame(10'000'000, 10'416'667, nullptr);
    }
    std::cerr << "stage=requested-frame hr=0x" << std::hex << result << '\n';
    const bool passed = SUCCEEDED(result) && consumer->received_valid_frame();

    if (consumer->provider()) consumer->provider()->Disconnect();
    std::cerr << "stage=disconnected\n";
    if (graph && renderer) graph->RemoveFilter(renderer);
    std::cerr << "stage=removed-renderer\n";
    if (graph && consumer) graph->RemoveFilter(consumer);
    std::cerr << "stage=removed-consumer\n";
    if (source) source->Release();
    std::cerr << "stage=released-source\n";
    if (renderer) renderer->Release();
    std::cerr << "stage=released-renderer\n";
    if (graph) graph->Release();
    std::cerr << "stage=released-graph\n";
    if (consumer) consumer->Release();
    std::cerr << "stage=released-consumer\n";
    FreeLibrary(module);
    std::cerr << "stage=freed-dll\n";
    CoUninitialize();

    if (!passed) {
        std::cerr << "MPC-HC provider contract failed: 0x" << std::hex << result << '\n';
        return 1;
    }
    std::cout << "MPC-HC provider contract passed: 640x360 premultiplied frame\n";
    return 0;
}
