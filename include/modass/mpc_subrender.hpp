#pragma once

// SubRender interface ABI originally published as SubRenderIntf.h 1.0.9.
// Copyright (C) 2011-2015, BSD license.

#ifdef _WIN32

#include <dshow.h>

MIDL_INTERFACE("7CFD3728-235E-4430-9A2D-9F25F426BD70")
ISubRenderOptions : public IUnknown {
public:
    virtual HRESULT STDMETHODCALLTYPE GetBool(LPCSTR, bool*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetInt(LPCSTR, int*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetSize(LPCSTR, SIZE*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetRect(LPCSTR, RECT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetUlonglong(LPCSTR, ULONGLONG*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDouble(LPCSTR, double*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetString(LPCSTR, LPWSTR*, int*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetBin(LPCSTR, LPVOID*, int*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetBool(LPCSTR, bool) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetInt(LPCSTR, int) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetSize(LPCSTR, SIZE) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetRect(LPCSTR, RECT) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetUlonglong(LPCSTR, ULONGLONG) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDouble(LPCSTR, double) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetString(LPCSTR, LPWSTR, int) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetBin(LPCSTR, LPVOID, int) = 0;
};

struct ISubRenderProvider;
struct ISubRenderFrame;

MIDL_INTERFACE("9DF90966-FE9F-4F0E-881E-DAF8A572D900")
ISubRenderConsumer : public ISubRenderOptions {
public:
    virtual HRESULT STDMETHODCALLTYPE GetMerit(ULONG*) = 0;
    virtual HRESULT STDMETHODCALLTYPE Connect(ISubRenderProvider*) = 0;
    virtual HRESULT STDMETHODCALLTYPE Disconnect() = 0;
    virtual HRESULT STDMETHODCALLTYPE DeliverFrame(REFERENCE_TIME, REFERENCE_TIME,
                                                    LPVOID, ISubRenderFrame*) = 0;
};

MIDL_INTERFACE("1A1737C8-2BF8-4BEA-97EA-3AB4FA8F7AC9")
ISubRenderConsumer2 : public ISubRenderConsumer {
public:
    virtual HRESULT STDMETHODCALLTYPE Clear(REFERENCE_TIME clearNewerThan = 0) = 0;
};

MIDL_INTERFACE("20752113-C883-455A-BA7B-ABA4E9115CA8")
ISubRenderProvider : public ISubRenderOptions {
public:
    virtual HRESULT STDMETHODCALLTYPE RequestFrame(REFERENCE_TIME, REFERENCE_TIME,
                                                    LPVOID) = 0;
    virtual HRESULT STDMETHODCALLTYPE Disconnect() = 0;
};

MIDL_INTERFACE("81746AB5-9407-4B43-A014-1FAAC340F973")
ISubRenderFrame : public IUnknown {
public:
    virtual HRESULT STDMETHODCALLTYPE GetOutputRect(RECT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetClipRect(RECT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetBitmapCount(int*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetBitmap(int, ULONGLONG*, POINT*, SIZE*,
                                                LPCVOID*, int*) = 0;
};

EXTERN_C const CLSID CLSID_ModASSSubtitleRenderer;

#endif
