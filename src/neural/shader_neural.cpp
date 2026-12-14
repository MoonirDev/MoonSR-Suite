#include "neural/neural_bridge.h"

#include "gpu/gpu_device.h"
#include "g_ps_nr_compose.h"
#include "g_ps_nr_infer.h"
#include "g_vs_fullscreen.h"

#include <algorithm>
#include <cstddef>
#include <cmath>
#include <cstring>
#include <deque>

namespace moonsr {
namespace {
using Microsoft::WRL::ComPtr;

struct Constants {
    float origin[2], extent[2];
    float inverseTextureSize[2], detailAmount, toneAmount;
    uint32_t hdr, adjustPicture;
    float unused[2]; // float3 begins at the next constant register.
    float pictureGain[3], contrast;
    float midtones, shadows, highlights, saturation;
    float vibrance, sharpen, padding[2];
};
static_assert(sizeof(Constants) == 96 && offsetof(Constants, pictureGain) == 48);

float Percent(uint32_t value, uint32_t limit) {
    return static_cast<float>(std::min(value, limit)) * .01f;
}

bool SetPicture(const PictureSettings& picture, Constants& c) {
    if (!picture.enabled || (picture.exposure == 0 && picture.contrast == 0 && picture.midtones == 0 &&
        picture.shadows == 0 && picture.highlights == 0 && picture.saturation == 100 && picture.vibrance == 0 &&
        picture.temperature == 0 && picture.tint == 0 && picture.sharpen == 0)) return false;
    const auto value = [](int32_t input, int32_t low, int32_t high) {
        return static_cast<float>(std::clamp(input, low, high)) * .01f;
    };
    const float t = value(picture.temperature, -200, 200);
    const float tint = value(picture.tint, -200, 200);
    const float red = std::exp2(.35f * t + .15f * tint);
    const float green = std::exp2(-.30f * tint);
    const float blue = std::exp2(-.35f * t + .15f * tint);
    const float exposure = std::exp2(value(picture.exposure, -400, 400)) /
                           (.2126f * red + .7152f * green + .0722f * blue);
    c.pictureGain[0] = red * exposure;
    c.pictureGain[1] = green * exposure;
    c.pictureGain[2] = blue * exposure;
    c.contrast = value(picture.contrast, -200, 200);
    c.midtones = value(picture.midtones, -200, 200);
    c.shadows = value(picture.shadows, -200, 200);
    c.highlights = value(picture.highlights, -200, 200);
    c.saturation = value(picture.saturation, 0, 400);
    c.vibrance = value(picture.vibrance, -100, 200);
    c.sharpen = value(picture.sharpen, 0, 400);
    return true;
}

struct Target {
    Size size{};
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> srv;

    bool Ensure(ID3D11Device* device, Size dimensions, DXGI_FORMAT pixelFormat) {
        if (texture && size == dimensions && format == pixelFormat) return true;
        Target next;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = dimensions.width;
        desc.Height = dimensions.height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = pixelFormat;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &next.texture)) ||
            FAILED(device->CreateRenderTargetView(next.texture.Get(), nullptr, &next.rtv)) ||
            FAILED(device->CreateShaderResourceView(next.texture.Get(), nullptr, &next.srv))) return false;
        next.size = dimensions;
        next.format = pixelFormat;
        *this = std::move(next);
        return true;
    }
};

class ShaderNeural final : public NeuralBridge {
public:
    ShaderNeural(GpuDevice& device, const NeuralSettings& settings)
        : device_(device.Device()), context_(device.Context()), settings_(settings) {}

    bool Initialize() {
        D3D11_BUFFER_DESC buffer{};
        buffer.ByteWidth = sizeof(Constants);
        buffer.Usage = D3D11_USAGE_DYNAMIC;
        buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        buffer.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        D3D11_SAMPLER_DESC sampler{};
        sampler.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
        D3D11_RASTERIZER_DESC raster{};
        raster.FillMode = D3D11_FILL_SOLID;
        raster.CullMode = D3D11_CULL_NONE;
        raster.DepthClipEnable = TRUE;
        return SUCCEEDED(device_->CreateVertexShader(g_vs_fullscreen, sizeof(g_vs_fullscreen), nullptr, &vertex_)) &&
               SUCCEEDED(device_->CreatePixelShader(g_ps_nr_infer, sizeof(g_ps_nr_infer), nullptr, &infer_)) &&
               SUCCEEDED(device_->CreatePixelShader(g_ps_nr_compose, sizeof(g_ps_nr_compose), nullptr, &compose_)) &&
               SUCCEEDED(device_->CreateBuffer(&buffer, nullptr, &constants_)) &&
               SUCCEEDED(device_->CreateSamplerState(&sampler, &sampler_)) &&
               SUCCEEDED(device_->CreateRasterizerState(&raster, &raster_));
    }

    bool SupportsLiveSettings() const override { return true; }
    bool UpdateSettings(const NeuralSettings& settings, std::wstring&) override {
        if (settings.runtime != NeuralRuntime::Shader) return false;
        settings_ = settings;
        return true;
    }

    bool Process(ID3D11Texture2D* input, const RectI& rect, int64_t qpc, uint64_t sequence, bool reset, const PictureSettings& picture,
                 ID3D11Texture2D*& enhanced, RectI& enhancedRect, std::wstring& error) override {
        return ProcessWithGuide(input, rect, nullptr, qpc, sequence, reset, picture, enhanced, enhancedRect, error);
    }

    bool ProcessWithGuide(ID3D11Texture2D* input, const RectI& rect, ID3D11Texture2D*, int64_t,
                          uint64_t, bool, const PictureSettings& picture,
                          ID3D11Texture2D*& enhanced, RectI& enhancedRect, std::wstring& error) override {
        enhanced = nullptr;
        enhancedRect = {};
        if (!input || rect.Empty() || rect.left < 0 || rect.top < 0) {
            error = L"MoonNR received an invalid texture or crop.";
            return false;
        }
        D3D11_TEXTURE2D_DESC desc{};
        input->GetDesc(&desc);
        const bool hdr = desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
        if ((!hdr && desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM && desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM) ||
            desc.ArraySize != 1 || desc.SampleDesc.Count != 1 ||
            static_cast<uint32_t>(rect.right) > desc.Width || static_cast<uint32_t>(rect.bottom) > desc.Height) {
            error = L"MoonNR needs a BGRA8, RGBA8 or scRGB frame with a valid crop.";
            return false;
        }
        const Size size{static_cast<uint32_t>(rect.Width()), static_cast<uint32_t>(rect.Height())};
        Constants c{};
        c.origin[0] = static_cast<float>(rect.left);
        c.origin[1] = static_cast<float>(rect.top);
        c.extent[0] = static_cast<float>(size.width);
        c.extent[1] = static_cast<float>(size.height);
        c.inverseTextureSize[0] = 1.f / static_cast<float>(desc.Width);
        c.inverseTextureSize[1] = 1.f / static_cast<float>(desc.Height);
        c.hdr = hdr;
        c.adjustPicture = SetPicture(picture, c);
        const float intensity = Percent(settings_.intensityPercent, 200);
        c.detailAmount = .65f * intensity * Percent(settings_.structurePercent, 200) *
                         Percent(settings_.detailPercent, 400);
        c.toneAmount = 1.8f * intensity * Percent(settings_.tonePercent, 200);
        const bool enhance = c.detailAmount > 0 || c.toneAmount > 0;
        if (!enhance && !c.adjustPicture) {
            enhanced = input;
            enhancedRect = rect;
            return true;
        }
        auto* source = SourceView(input);
        if (!source) {
            error = L"MoonNR could not sample the input texture.";
            return false;
        }
        const uint32_t passes = enhance ? std::clamp(settings_.passes, 1u, 20u) : 1u;
        if (enhance && !residual_.Ensure(device_, WorkingSize(size), DXGI_FORMAT_R16G16_FLOAT)) {
            error = L"MoonNR could not allocate its inference target.";
            return false;
        }

        context_->IASetInputLayout(nullptr);
        context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context_->VSSetShader(vertex_.Get(), nullptr, 0);
        context_->GSSetShader(nullptr, nullptr, 0);
        context_->HSSetShader(nullptr, nullptr, 0);
        context_->DSSetShader(nullptr, nullptr, 0);
        context_->RSSetState(raster_.Get());
        context_->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
        context_->OMSetDepthStencilState(nullptr, 0);
        context_->PSSetConstantBuffers(0, 1, constants_.GetAddressOf());
        context_->PSSetSamplers(0, 1, sampler_.GetAddressOf());

        // Keep every iteration on the chosen GPU. Only the first input has a capture crop.
        // Reuse two color targets and one residual, regardless of the number of passes.
        Target* destination = input == output_.texture.Get() ? &alternate_ : &output_;
        const bool adjust = c.adjustPicture != 0;
        for (uint32_t pass = 0; pass < passes; ++pass) {
            if (!destination->Ensure(device_, size, desc.Format)) {
                error = L"MoonNR could not allocate its color target.";
                return false;
            }
            const bool last = pass + 1 == passes;
            c.adjustPicture = adjust && last;
            if (pass == 1) {
                c.origin[0] = c.origin[1] = 0;
                c.inverseTextureSize[0] = 1.f / c.extent[0];
                c.inverseTextureSize[1] = 1.f / c.extent[1];
            }
            if (pass <= 1 || c.adjustPicture) {
                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (FAILED(context_->Map(constants_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                    error = L"MoonNR could not upload its settings.";
                    return false;
                }
                std::memcpy(mapped.pData, &c, sizeof(c));
                context_->Unmap(constants_.Get(), 0);
            }
            if (enhance) Draw(infer_.Get(), residual_, source, nullptr);
            Draw(compose_.Get(), *destination, source, enhance ? residual_.srv.Get() : nullptr);
            if (last) break;
            source = destination->srv.Get();
            destination = destination == &output_ ? &alternate_ : &output_;
        }
        enhanced = destination->texture.Get();
        enhancedRect = {0, 0, rect.Width(), rect.Height()};
        return true;
    }

private:
    Size WorkingSize(Size size) const {
        const float presetScale = settings_.shaderPreset == 1 ? 1.f : settings_.shaderPreset == 2 ? .5f : .75f;
        const float superliteScales[] = {.75f, .67f, .5f, .33f};
        const float superlite = settings_.superlite ? superliteScales[std::min(settings_.superliteQuality, 3u)] : 1.f;
        const float custom = Percent(std::max(settings_.resolutionPercent, 25u), 100);
        const float requested = presetScale * custom * superlite;
        const float scale = std::min(requested, std::min(3840.f / static_cast<float>(size.width),
                                                         2160.f / static_cast<float>(size.height)));
        return {std::max(1u, static_cast<uint32_t>(std::lround(static_cast<float>(size.width) * scale))),
                std::max(1u, static_cast<uint32_t>(std::lround(static_cast<float>(size.height) * scale)))};
    }

    ID3D11ShaderResourceView* SourceView(ID3D11Texture2D* input) {
        if (input == output_.texture.Get()) return output_.srv.Get();
        if (input == alternate_.texture.Get()) return alternate_.srv.Get();
        for (const auto& item : sources_) {
            if (item.texture.Get() == input) return item.view.Get();
        }
        Source next;
        next.texture = input;
        if (FAILED(device_->CreateShaderResourceView(input, nullptr, &next.view))) return nullptr;
        if (sources_.size() >= 8) sources_.pop_front();
        sources_.push_back(std::move(next));
        return sources_.back().view.Get();
    }

    void Draw(ID3D11PixelShader* shader, const Target& target, ID3D11ShaderResourceView* source,
              ID3D11ShaderResourceView* residual) {
        const D3D11_VIEWPORT viewport{0, 0, static_cast<float>(target.size.width),
                                     static_cast<float>(target.size.height), 0, 1};
        auto* rtv = target.rtv.Get();
        ID3D11ShaderResourceView* resources[] = {source, residual};
        context_->RSSetViewports(1, &viewport);
        context_->OMSetRenderTargets(1, &rtv, nullptr);
        context_->PSSetShader(shader, nullptr, 0);
        context_->PSSetShaderResources(0, 2, resources);
        context_->Draw(3, 0);
        ID3D11ShaderResourceView* empty[2]{};
        context_->PSSetShaderResources(0, 2, empty);
        context_->OMSetRenderTargets(0, nullptr, nullptr);
    }

    struct Source {
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11ShaderResourceView> view;
    };
    ID3D11Device* device_;
    ID3D11DeviceContext* context_;
    NeuralSettings settings_;
    std::deque<Source> sources_;
    Target output_, alternate_, residual_;
    ComPtr<ID3D11VertexShader> vertex_;
    ComPtr<ID3D11PixelShader> infer_, compose_;
    ComPtr<ID3D11Buffer> constants_;
    ComPtr<ID3D11SamplerState> sampler_;
    ComPtr<ID3D11RasterizerState> raster_;
};
} // namespace

std::unique_ptr<NeuralBridge> NeuralBridge::CreateShader(GpuDevice& device, const NeuralSettings& settings,
                                                        std::wstring& error) {
    auto runtime = std::make_unique<ShaderNeural>(device, settings);
    if (runtime->Initialize()) return runtime;
    error = L"Could not initialize MoonNR on the selected Direct3D 11 GPU.";
    return nullptr;
}
} // namespace moonsr
