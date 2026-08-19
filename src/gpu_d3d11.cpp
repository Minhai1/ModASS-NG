#include "gpu_compositor.hpp"

#ifdef _WIN32

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <sstream>
#include <unordered_map>

namespace modass::detail {
namespace {

using Microsoft::WRL::ComPtr;

constexpr const char* shader_source = R"hlsl(
cbuffer CommandConstants : register(b0) {
    float4 LeftTop;
    float4 RightTop;
    float4 LeftBottom;
    float4 RightBottom;
    float4 Bounds;
    float4 ClipRect;
    float4 Params;
    float4 Extra;
};

Texture2D<float> Coverage : register(t0);
Texture2D<float> VectorClip : register(t1);
RWTexture2D<float4> Output : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint width, height;
    Output.GetDimensions(width, height);
    if (id.x >= width || id.y >= height) return;

    float coverage = Coverage.Load(int3(id.xy, 0));
    if (coverage <= 0.0) return;

    if (Params.y > 0.5) {
        bool inside = id.x >= ClipRect.x && id.x <= ClipRect.z &&
                      id.y >= ClipRect.y && id.y <= ClipRect.w;
        bool inverse = Params.z > 0.5;
        if (inside == inverse) return;
    }
    if (Params.w > 0.5) {
        bool inside = VectorClip.Load(int3(id.xy, 0)) > 0.5;
        bool inverse = Extra.x > 0.5;
        if (inside == inverse) return;
    }
    if (Extra.y > 0.5 && (float(id.x) < Extra.z || float(id.x) >= Extra.w)) return;

    float u = saturate((float(id.x) - Bounds.x) / max(1.0, Bounds.z - Bounds.x));
    float v = saturate((float(id.y) - Bounds.y) / max(1.0, Bounds.w - Bounds.y));
    float4 top = lerp(LeftTop, RightTop, u);
    float4 bottom = lerp(LeftBottom, RightBottom, u);
    float4 source = lerp(top, bottom, v);
    float sourceAlpha = source.a * coverage * Params.x;
    if (sourceAlpha <= 0.0) return;

    float4 target = Output[id.xy];
    float outputAlpha = sourceAlpha + target.a * (1.0 - sourceAlpha);
    float3 outputRgb = outputAlpha > 0.0
        ? (source.rgb * sourceAlpha + target.rgb * target.a * (1.0 - sourceAlpha)) / outputAlpha
        : float3(0.0, 0.0, 0.0);
    Output[id.xy] = float4(outputRgb, outputAlpha);
}
)hlsl";

struct alignas(16) CommandConstants {
    float colors[4][4]{};
    float bounds[4]{};
    float clip_rect[4]{};
    float params[4]{};
    float extra[4]{};
};

std::string hresult_text(const char* operation, HRESULT result) {
    std::ostringstream stream;
    stream << operation << " failed (HRESULT 0x" << std::hex
           << static_cast<unsigned long>(result) << ')';
    return stream.str();
}

class D3D11Compositor {
public:
    D3D11Compositor() { initialize(); }

    bool ready() const { return ready_; }
    const std::string& error() const { return error_; }

    bool composite(int width, int height, Color background,
                   const std::vector<CompositeCommand>& commands,
                   Image& output, std::string& error) {
        if (!ready_) {
            error = error_;
            return false;
        }

        D3D11_TEXTURE2D_DESC output_desc{};
        output_desc.Width = static_cast<UINT>(width);
        output_desc.Height = static_cast<UINT>(height);
        output_desc.MipLevels = 1;
        output_desc.ArraySize = 1;
        output_desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        output_desc.SampleDesc.Count = 1;
        output_desc.Usage = D3D11_USAGE_DEFAULT;
        output_desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        ComPtr<ID3D11Texture2D> output_texture;
        HRESULT result = device_->CreateTexture2D(&output_desc, nullptr, &output_texture);
        if (FAILED(result)) {
            error = hresult_text("CreateTexture2D(output)", result);
            return false;
        }
        ComPtr<ID3D11UnorderedAccessView> output_uav;
        result = device_->CreateUnorderedAccessView(output_texture.Get(), nullptr, &output_uav);
        if (FAILED(result)) {
            error = hresult_text("CreateUnorderedAccessView", result);
            return false;
        }
        const float clear[4]{
            background.r / 255.0F,
            background.g / 255.0F,
            background.b / 255.0F,
            background.opacity / 255.0F,
        };
        context_->ClearUnorderedAccessViewFloat(output_uav.Get(), clear);
        context_->CSSetShader(shader_.Get(), nullptr, 0);
        ID3D11UnorderedAccessView* raw_uav = output_uav.Get();
        context_->CSSetUnorderedAccessViews(0, 1, &raw_uav, nullptr);

        for (const auto& command : commands) {
            if (!command.mask || command.mask->size() != static_cast<std::size_t>(width * height)) {
                error = "invalid GPU coverage mask";
                return false;
            }
            auto mask_srv = make_mask(*command.mask, width, height, command.cacheable,
                                      command.cache_key, error);
            if (!mask_srv) return false;
            ComPtr<ID3D11ShaderResourceView> vector_srv;
            if (command.vector_clip_mask) {
                vector_srv = make_mask(*command.vector_clip_mask, width, height,
                                       command.cacheable,
                                       command.cache_key ^ 0x9e3779b97f4a7c15ULL, error);
                if (!vector_srv) return false;
            }
            ID3D11ShaderResourceView* views[2]{mask_srv.Get(), vector_srv.Get()};
            context_->CSSetShaderResources(0, 2, views);

            CommandConstants constants{};
            for (std::size_t corner = 0; corner < 4; ++corner) {
                const Color color = command.material.corners[corner];
                constants.colors[corner][0] = color.r / 255.0F;
                constants.colors[corner][1] = color.g / 255.0F;
                constants.colors[corner][2] = color.b / 255.0F;
                constants.colors[corner][3] = color.opacity / 255.0F;
            }
            constants.bounds[0] = static_cast<float>(command.left);
            constants.bounds[1] = static_cast<float>(command.top);
            constants.bounds[2] = static_cast<float>(command.right);
            constants.bounds[3] = static_cast<float>(command.bottom);
            constants.params[0] = command.event_opacity;
            if (command.rectangular_clip) {
                constants.params[1] = 1.0F;
                constants.params[2] = command.rectangular_clip->inverse ? 1.0F : 0.0F;
                constants.clip_rect[0] = command.rectangular_clip->left;
                constants.clip_rect[1] = command.rectangular_clip->top;
                constants.clip_rect[2] = command.rectangular_clip->right;
                constants.clip_rect[3] = command.rectangular_clip->bottom;
            }
            if (command.vector_clip_mask) {
                constants.params[3] = 1.0F;
                constants.extra[0] = command.vector_clip_inverse ? 1.0F : 0.0F;
            }
            if (command.horizontal_clip) {
                constants.extra[1] = 1.0F;
                constants.extra[2] = command.horizontal_clip->left;
                constants.extra[3] = command.horizontal_clip->right;
            }
            context_->UpdateSubresource(constant_buffer_.Get(), 0, nullptr, &constants, 0, 0);
            ID3D11Buffer* raw_constants = constant_buffer_.Get();
            context_->CSSetConstantBuffers(0, 1, &raw_constants);
            context_->Dispatch((static_cast<UINT>(width) + 7U) / 8U,
                               (static_cast<UINT>(height) + 7U) / 8U, 1);

            ID3D11ShaderResourceView* null_views[2]{nullptr, nullptr};
            context_->CSSetShaderResources(0, 2, null_views);
        }

        ID3D11UnorderedAccessView* null_uav = nullptr;
        context_->CSSetUnorderedAccessViews(0, 1, &null_uav, nullptr);
        output_desc.Usage = D3D11_USAGE_STAGING;
        output_desc.BindFlags = 0;
        output_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> staging;
        result = device_->CreateTexture2D(&output_desc, nullptr, &staging);
        if (FAILED(result)) {
            error = hresult_text("CreateTexture2D(staging)", result);
            return false;
        }
        context_->CopyResource(staging.Get(), output_texture.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        result = context_->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
        if (FAILED(result)) {
            error = hresult_text("Map(staging)", result);
            return false;
        }
        output.width = width;
        output.height = height;
        output.rgba.resize(static_cast<std::size_t>(width * height * 4));
        for (int y = 0; y < height; ++y) {
            const auto* row = reinterpret_cast<const float*>(
                static_cast<const std::uint8_t*>(mapped.pData) +
                static_cast<std::size_t>(y) * mapped.RowPitch);
            for (int x = 0; x < width; ++x) {
                const auto destination = static_cast<std::size_t>((y * width + x) * 4);
                for (std::size_t channel = 0; channel < 4; ++channel) {
                    output.rgba[destination + channel] = static_cast<std::uint8_t>(
                        std::clamp(static_cast<int>(std::lround(
                            std::clamp(row[x * 4 + channel], 0.0F, 1.0F) * 255.0F)), 0, 255));
                }
            }
        }
        context_->Unmap(staging.Get(), 0);
        return true;
    }

private:
    void initialize() {
        constexpr std::array<D3D_FEATURE_LEVEL, 2> levels{
            D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        D3D_FEATURE_LEVEL selected{};
        HRESULT result = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
            levels.data(), static_cast<UINT>(levels.size()), D3D11_SDK_VERSION,
            &device_, &selected, &context_);
        if (result == E_INVALIDARG) {
            result = D3D11CreateDevice(
                nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                &levels[1], 1, D3D11_SDK_VERSION, &device_, &selected, &context_);
        }
        if (FAILED(result)) {
            result = D3D11CreateDevice(
                nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                &levels[1], 1, D3D11_SDK_VERSION, &device_, &selected, &context_);
        }
        if (FAILED(result)) {
            error_ = hresult_text("D3D11CreateDevice", result);
            return;
        }

        ComPtr<ID3DBlob> bytecode;
        ComPtr<ID3DBlob> diagnostics;
        result = D3DCompile(shader_source, std::strlen(shader_source), "modass_composite.hlsl",
                            nullptr, nullptr, "main", "cs_5_0",
                            D3DCOMPILE_ENABLE_STRICTNESS, 0, &bytecode, &diagnostics);
        if (FAILED(result)) {
            error_ = diagnostics
                         ? std::string(static_cast<const char*>(diagnostics->GetBufferPointer()),
                                       diagnostics->GetBufferSize())
                         : hresult_text("D3DCompile", result);
            return;
        }
        result = device_->CreateComputeShader(bytecode->GetBufferPointer(), bytecode->GetBufferSize(),
                                               nullptr, &shader_);
        if (FAILED(result)) {
            error_ = hresult_text("CreateComputeShader", result);
            return;
        }
        D3D11_BUFFER_DESC buffer_desc{};
        buffer_desc.ByteWidth = sizeof(CommandConstants);
        buffer_desc.Usage = D3D11_USAGE_DEFAULT;
        buffer_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        result = device_->CreateBuffer(&buffer_desc, nullptr, &constant_buffer_);
        if (FAILED(result)) {
            error_ = hresult_text("CreateBuffer(constants)", result);
            return;
        }
        ready_ = true;
    }

    ComPtr<ID3D11ShaderResourceView> make_mask(const std::vector<std::uint8_t>& pixels,
                                               int width, int height, bool cacheable,
                                               std::uint64_t cache_key, std::string& error) {
        if (pixels.size() != static_cast<std::size_t>(width * height)) {
            error = "GPU mask dimensions do not match";
            return {};
        }
        if (cacheable) {
            if (const auto cached = mask_cache_.find(cache_key); cached != mask_cache_.end()) {
                return cached->second;
            }
        }
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = static_cast<UINT>(width);
        desc.Height = static_cast<UINT>(height);
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA data{};
        data.pSysMem = pixels.data();
        data.SysMemPitch = static_cast<UINT>(width);
        ComPtr<ID3D11Texture2D> texture;
        HRESULT result = device_->CreateTexture2D(&desc, &data, &texture);
        if (FAILED(result)) {
            error = hresult_text("CreateTexture2D(mask)", result);
            return {};
        }
        ComPtr<ID3D11ShaderResourceView> view;
        result = device_->CreateShaderResourceView(texture.Get(), nullptr, &view);
        if (FAILED(result)) {
            error = hresult_text("CreateShaderResourceView(mask)", result);
            return {};
        }
        if (cacheable) {
            if (mask_cache_.size() >= 64) mask_cache_.clear();
            mask_cache_.emplace(cache_key, view);
        }
        return view;
    }

    bool ready_ = false;
    std::string error_;
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11ComputeShader> shader_;
    ComPtr<ID3D11Buffer> constant_buffer_;
    std::unordered_map<std::uint64_t, ComPtr<ID3D11ShaderResourceView>> mask_cache_;
};

D3D11Compositor& compositor() {
    // Releasing D3D objects from a thread-local destructor while a DirectShow
    // plug-in is being detached can enter the display driver under loader lock.
    // Keep one compositor for the process lifetime; Windows reclaims it safely
    // when the host process exits.
    thread_local D3D11Compositor* instance = new D3D11Compositor();
    return *instance;
}

}  // namespace

bool d3d11_compositor_available() {
    return compositor().ready();
}

bool composite_d3d11(int width, int height, Color background,
                     const std::vector<CompositeCommand>& commands,
                     Image& output, std::string& error) {
    return compositor().composite(width, height, background, commands, output, error);
}

}  // namespace modass::detail

#endif
