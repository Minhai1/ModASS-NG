#include "modass/mpc_subrender.hpp"

#include <iostream>
#include <string>

namespace {
constexpr CLSID filter_clsid = {
    0x12938426, 0x35ff, 0x4889, {0x93, 0xd0, 0xda, 0x6a, 0x3c, 0xc2, 0x20, 0x1f}};
}

int wmain(int argc, wchar_t** argv) {
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(initialized)) {
        std::wcerr << L"CoInitializeEx failed: 0x" << std::hex << initialized << L'\n';
        return 1;
    }

    IBaseFilter* filter = nullptr;
    HRESULT result = CoCreateInstance(filter_clsid, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&filter));
    if (FAILED(result)) {
        std::wcerr << L"CoCreateInstance failed: 0x" << std::hex << result << L'\n';
        CoUninitialize();
        return 2;
    }

    ISubRenderProvider* provider = nullptr;
    IFileSourceFilter* source = nullptr;
    result = filter->QueryInterface(__uuidof(ISubRenderProvider),
                                    reinterpret_cast<void**>(&provider));
    if (SUCCEEDED(result)) result = filter->QueryInterface(IID_PPV_ARGS(&source));
    if (FAILED(result)) {
        std::wcerr << L"required interface missing: 0x" << std::hex << result << L'\n';
        if (provider) provider->Release();
        filter->Release();
        CoUninitialize();
        return 3;
    }

    if (argc >= 2) {
        result = source->Load(argv[1], nullptr);
        if (FAILED(result)) {
            std::wcerr << L"ASS load failed: 0x" << std::hex << result << L'\n';
            source->Release();
            provider->Release();
            filter->Release();
            CoUninitialize();
            return 4;
        }
    }

    LPWSTR name = nullptr;
    LPWSTR version = nullptr;
    provider->GetString("name", &name, nullptr);
    provider->GetString("version", &version, nullptr);
    std::wcout << L"registered=yes provider=" << (name ? name : L"?")
               << L" version=" << (version ? version : L"?")
               << L" ass_loaded=" << (argc >= 2 ? L"yes" : L"no") << L'\n';
    if (name) LocalFree(name);
    if (version) LocalFree(version);

    source->Release();
    provider->Release();
    filter->Release();
    CoUninitialize();
    return 0;
}
