#include "neural/neural_bridge.h"

#include "gpu/gpu_device.h"
#include "g_ps_nr_compose.h"
#include "g_ps_nr_faces.h"
#include "g_ps_nr_smooth.h"
#include "g_ps_nr_infer.h"
#include "g_ps_nr_survey.h"
#include "g_ps_nr_light.h"
#include "g_ps_nr_light_texture.h"
#include "g_ps_nr_surround.h"
#include "g_ps_nr_irradiance.h"
#include "g_ps_nr_project_lights.h"
#include "g_ps_nr_filter_diffuse.h"
#include "g_ps_nr_infer_v2.h"
#include "g_ps_nr_refine_v2.h"
#include "g_ps_nr_compose_v2.h"
#include "g_ps_nr_texture.h"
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
    uint32_t protectFaces, unused;
    float pictureGain[3], contrast;
    float midtones, shadows, highlights, saturation;
    float vibrance, sharpen, textureRelief, textureHeadroom;
};
static_assert(sizeof(Constants) == 96 && offsetof(Constants, pictureGain) == 48);

struct SurfaceConstants {
    float uvScale[2], inverseFrame[2];
    uint32_t hasHistory, hasMotion, hasDepth, cutIndex;
};
static_assert(sizeof(SurfaceConstants) == 32);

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
               SUCCEEDED(device_->CreatePixelShader(g_ps_nr_faces, sizeof(g_ps_nr_faces), nullptr, &faces_)) &&
               SUCCEEDED(device_->CreatePixelShader(g_ps_nr_smooth, sizeof(g_ps_nr_smooth), nullptr, &smooth_)) &&
               SUCCEEDED(device_->CreateBuffer(&buffer, nullptr, &constants_)) &&
               SUCCEEDED(device_->CreateSamplerState(&sampler, &sampler_)) &&
               SUCCEEDED(device_->CreateRasterizerState(&raster, &raster_));
    }

    bool SupportsLiveSettings() const override { return true; }
    void SetSurfaceGuide(const NeuralSurfaceGuide& guide) override { guide_ = guide; }

    bool UpdateSettings(const NeuralSettings& settings, std::wstring&) override {
        if (settings.runtime != NeuralRuntime::Shader) return false;
        if (settings != settings_) {
            historyValid_ = false;
            guide_ = {};
        }
        settings_ = settings;
        return true;
    }

    bool Process(ID3D11Texture2D* input, const RectI& rect, int64_t qpc, uint64_t sequence, bool reset,
                 const PictureSettings& picture,
                 ID3D11Texture2D*& enhanced, RectI& enhancedRect, std::wstring& error) override {
        return ProcessWithGuide(input, rect, nullptr, qpc, sequence, reset, picture, enhanced, enhancedRect, error);
    }

    bool ProcessWithGuide(ID3D11Texture2D* input, const RectI& rect, ID3D11Texture2D*, int64_t qpc,
                          uint64_t sequence, bool reset, const PictureSettings& picture,
                          ID3D11Texture2D*& enhanced, RectI& enhancedRect, std::wstring& error) override {
        // Borrowed views belong to one capture. A failed or bypassed frame
        // invalidates history, even if the next crop happens to be identical.
        const auto guide = guide_;
        guide_ = {};
        const bool continuous = historyValid_ && !reset && !guide.skipHistory && historyRect_ == rect &&
            sequence == historySequence_ + 1 && qpc > historyQpc_ && QpcToMs(qpc - historyQpc_) <= 250.;
        historyValid_ = false;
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
        const bool v2 = enhance && settings_.moonModel == 2;
        const bool linked = continuous && desc.Format == historyFormat_;
        const auto format = v2 ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R16G16_FLOAT;
        if (enhance && !residual_.Ensure(device_, WorkingSize(size), format)) {
            error = L"MoonNR could not allocate its inference target.";
            return false;
        }

        c.protectFaces = enhance && !settings_.enhanceFaces;
        const bool classify = c.protectFaces || v2;
        if (classify) {
            // Bound classification cost with one cell per 16 pixels
            // at full HD. Small captures still need enough cells around eyes.
            const uint32_t step = std::clamp(std::min(size.width, size.height) / 51u, 8u, 16u);
            const Size maskSize{(size.width + step - 1) / step, (size.height + step - 1) / step};
            if (!confidence_.Ensure(device_, maskSize, DXGI_FORMAT_R8_UNORM) ||
                !protection_.Ensure(device_, maskSize, DXGI_FORMAT_R8_UNORM)) {
                error = L"MoonNR could not allocate the face protection mask.";
                return false;
            }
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
        const float detail = c.detailAmount, tone = c.toneAmount;
        for (uint32_t pass = 0; pass < passes; ++pass) {
            if (!destination->Ensure(device_, size, desc.Format)) {
                error = L"MoonNR could not allocate its color target.";
                return false;
            }
            const bool last = pass + 1 == passes;
            c.adjustPicture = adjust && last;
            // V2 keeps refining from the previous result. Bound total energy
            // at high pass counts and reconstruct texture only on the first.
            if (v2) {
                const float step = static_cast<float>(pass);
                c.textureRelief = !pass && settings_.neuralTextureUpscaling ? 1.f : 0.f;
                c.textureHeadroom = passes > 1 ? .14f : 0.f;
                c.detailAmount = detail / (1 + .32f * step * step);
                c.toneAmount = tone / (1 + .55f * step * step);
            }
            if (pass == 1) {
                c.origin[0] = c.origin[1] = 0;
                c.inverseTextureSize[0] = 1.f / c.extent[0];
                c.inverseTextureSize[1] = 1.f / c.extent[1];
            }
            if (v2 || pass <= 1 || c.adjustPicture) {
                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (FAILED(context_->Map(constants_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                    error = L"MoonNR could not upload its settings.";
                    return false;
                }
                std::memcpy(mapped.pData, &c, sizeof(c));
                context_->Unmap(constants_.Get(), 0);
            }
            // Detect once from the unmodified crop. Reclassification of an
            // enhanced frame could make the protected area shrink on each pass.
            if (!pass && classify) {
                Draw(faces_.Get(), confidence_, source, nullptr);
                Draw(smooth_.Get(), protection_, confidence_.srv.Get(), nullptr);
            }
            if (v2) {
                if (!pass && !AnalyzeSurface(size, source, guide, linked && !guide.interpolated)) {
                    error = L"Could not prepare MoonNR v2 surface lighting.";
                    return false;
                }
                if (!pass) {
                    Draw(inferV2_.Get(), residual_, source, light_.srv.Get(), protection_.srv.Get(),
                         surface_[current_].srv.Get(), &guide, true, tone_[current_].rtv.Get());
                } else {
                    Draw(refineV2_.Get(), residual_, source, light_.srv.Get(), protection_.srv.Get(),
                         surface_[current_].srv.Get(), &guide, true);
                }
                if (last) {
                    ID3D11Buffer* empty = nullptr;
                    context_->PSSetConstantBuffers(1, 1, &empty);
                }
                const bool texture = !pass && settings_.neuralTextureUpscaling;
                Draw(texture ? textureV2_.Get() : composeV2_.Get(), *destination, source, residual_.srv.Get(),
                     protection_.srv.Get(), texture ? textureConfidence_.srv.Get() : nullptr);
            } else {
                if (enhance) Draw(infer_.Get(), residual_, source, nullptr);
                Draw(compose_.Get(), *destination, source, enhance ? residual_.srv.Get() : nullptr,
                     c.protectFaces ? protection_.srv.Get() : nullptr);
            }
            if (last) break;
            source = destination->srv.Get();
            destination = destination == &output_ ? &alternate_ : &output_;
        }
        if (v2 && guide.interpolated && linked) {
            // The generated frame used the spare target. Retain the original
            // surface and timestamp across any number of generated frames.
            current_ ^= 1;
            historySequence_ = sequence;
            historyValid_ = true;
        } else if (v2 && !guide.skipHistory && !guide.interpolated) {
            historyRect_ = rect;
            historySequence_ = sequence;
            historyQpc_ = qpc;
            historyFormat_ = desc.Format;
            historyValid_ = true;
        }
        enhanced = destination->texture.Get();
        enhancedRect = {0, 0, rect.Width(), rect.Height()};
        return true;
    }

private:
    bool InitializeV2() {
        if (surfaceCB_) return true;
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = sizeof(SurfaceConstants);
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        return SUCCEEDED(device_->CreatePixelShader(g_ps_nr_survey, sizeof(g_ps_nr_survey), nullptr,
                                                    survey_.ReleaseAndGetAddressOf())) &&
               SUCCEEDED(device_->CreatePixelShader(g_ps_nr_light, sizeof(g_ps_nr_light), nullptr,
                                                    gatherLight_.ReleaseAndGetAddressOf())) &&
               SUCCEEDED(device_->CreatePixelShader(g_ps_nr_light_texture, sizeof(g_ps_nr_light_texture), nullptr,
                                                    gatherLightTexture_.ReleaseAndGetAddressOf())) &&
               SUCCEEDED(device_->CreatePixelShader(g_ps_nr_surround, sizeof(g_ps_nr_surround), nullptr,
                                                    gatherSurround_.ReleaseAndGetAddressOf())) &&
               SUCCEEDED(device_->CreatePixelShader(g_ps_nr_irradiance, sizeof(g_ps_nr_irradiance), nullptr,
                                                    gatherIrradiance_.ReleaseAndGetAddressOf())) &&
               SUCCEEDED(device_->CreatePixelShader(g_ps_nr_filter_diffuse, sizeof(g_ps_nr_filter_diffuse), nullptr,
                                                    filterDiffuse_.ReleaseAndGetAddressOf())) &&
               SUCCEEDED(device_->CreatePixelShader(g_ps_nr_project_lights, sizeof(g_ps_nr_project_lights), nullptr,
                                                    projectLights_.ReleaseAndGetAddressOf())) &&
               SUCCEEDED(device_->CreatePixelShader(g_ps_nr_infer_v2, sizeof(g_ps_nr_infer_v2), nullptr,
                                                    inferV2_.ReleaseAndGetAddressOf())) &&
               SUCCEEDED(device_->CreatePixelShader(g_ps_nr_refine_v2, sizeof(g_ps_nr_refine_v2), nullptr,
                                                    refineV2_.ReleaseAndGetAddressOf())) &&
               SUCCEEDED(device_->CreatePixelShader(g_ps_nr_compose_v2, sizeof(g_ps_nr_compose_v2), nullptr,
                                                    composeV2_.ReleaseAndGetAddressOf())) &&
               SUCCEEDED(device_->CreatePixelShader(g_ps_nr_texture, sizeof(g_ps_nr_texture), nullptr,
                                                    textureV2_.ReleaseAndGetAddressOf())) &&
               SUCCEEDED(device_->CreateBuffer(&desc, nullptr, surfaceCB_.GetAddressOf()));
    }

    bool AnalyzeSurface(Size size, ID3D11ShaderResourceView* source, const NeuralSurfaceGuide& guide, bool history) {
        // One ping-pong update per frame at 1/4 resolution. Keep samples
        // denser on small inputs, where a reflection can span only a few pixels.
        const uint32_t step = std::clamp(std::min(size.width, size.height) / 210u, 2u, 4u);
        const Size cells{(size.width + step - 1) / step, (size.height + step - 1) / step};
        Target& next = surface_[current_ ^ 1];
        if (!InitializeV2() || !next.Ensure(device_, cells, DXGI_FORMAT_R16G16B16A16_FLOAT) ||
            !gloss_.Ensure(device_, cells, DXGI_FORMAT_R16G16B16A16_FLOAT) ||
            !sheen_.Ensure(device_, cells, DXGI_FORMAT_R16G16B16A16_FLOAT)) return false;
        // Compute the neighborhood lighting once from the original crop.
        // Later passes must not chase changes they made to the exposure.
        // Keep the 6x6 taps at least a pixel apart except at a partial tile.
        const uint32_t pitch = std::clamp(std::min(size.width, size.height) / 90u, 6u, 16u);
        const Size grid{(size.width + pitch - 1) / pitch, (size.height + pitch - 1) / pitch};
        const Size coarse{(grid.width + 3) / 4, (grid.height + 3) / 4};
        auto& illumination = radiance_[current_ ^ 1];
        auto& receiver = irradiance_[current_ ^ 1];
        if (!light_.Ensure(device_, grid, DXGI_FORMAT_R16G16B16A16_FLOAT) ||
            !tone_[current_ ^ 1].Ensure(device_, residual_.size, DXGI_FORMAT_R16G16_FLOAT) ||
            !illumination.Ensure(device_, grid, DXGI_FORMAT_R16G16B16A16_FLOAT) ||
            !receiver.Ensure(device_, grid, DXGI_FORMAT_R16G16B16A16_FLOAT) ||
            !transfer_.Ensure(device_, grid, DXGI_FORMAT_R16G16B16A16_FLOAT) ||
            !exchange_.Ensure(device_, grid, DXGI_FORMAT_R16G16B16A16_FLOAT) ||
            !occlusion_.Ensure(device_, grid, DXGI_FORMAT_R16G16B16A16_FLOAT) ||
            !incident_.Ensure(device_, grid, DXGI_FORMAT_R16G16B16A16_FLOAT) ||
            !surround_.Ensure(device_, coarse, DXGI_FORMAT_R16G16B16A16_FLOAT) ||
            !ambient_.Ensure(device_, coarse, DXGI_FORMAT_R16G16B16A16_FLOAT)) return false;
        Draw(gatherLight_.Get(), light_, source, nullptr);
        if (settings_.neuralTextureUpscaling) {
            // Store one bandwidth estimate per native pixel. An integer
            // pan must translate the response without changing its phase.
            if (!textureConfidence_.Ensure(device_, size, DXGI_FORMAT_R8G8B8A8_UNORM)) return false;
            Draw(gatherLightTexture_.Get(), textureConfidence_, source, nullptr);
        }
        Draw(gatherSurround_.Get(), surround_, light_.srv.Get(), nullptr, nullptr, nullptr, nullptr,
             false, ambient_.rtv.Get());
        const bool motion = guide.flow && guide.stats && !guide.skipHistory && !guide.interpolated;
        // Resolve visibility on the original light grid, including on
        // captures without a valid motion/depth guide. Ping-pong one
        // coefficient and its unmodified source color for rejection.
        auto& resolved = resolvedTransfer_[current_ ^ 1];
        auto& response = modulation_[current_ ^ 1];
        if (!received_.Ensure(device_, grid, DXGI_FORMAT_R16G16B16A16_FLOAT) ||
            !response.Ensure(device_, grid, DXGI_FORMAT_R16G16B16A16_FLOAT) ||
            !resolved.Ensure(device_, grid, DXGI_FORMAT_R16G16B16A16_FLOAT) ||
            !projected_.Ensure(device_, grid, DXGI_FORMAT_R16G16B16A16_FLOAT)) return false;
        haveProjection_ = motion && guide.depth;
        SurfaceConstants data{{guide.uvScale[0], guide.uvScale[1]}, {guide.inverseFrame[0], guide.inverseFrame[1]},
                              history, motion, motion && guide.depth, guide.cutIndex};
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context_->Map(surfaceCB_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
        std::memcpy(mapped.pData, &data, sizeof(data));
        context_->Unmap(surfaceCB_.Get(), 0);
        context_->PSSetConstantBuffers(1, 1, surfaceCB_.GetAddressOf());
        Draw(gatherIrradiance_.Get(), receiver, light_.srv.Get(), surround_.srv.Get(), nullptr,
             history ? radiance_[current_].srv.Get() : nullptr, &guide, false, illumination.rtv.Get(),
             incident_.rtv.Get(), occlusion_.rtv.Get());
        Draw(projectLights_.Get(), projected_, light_.srv.Get(), transfer_.srv.Get(), nullptr,
             history ? resolvedTransfer_[current_].srv.Get() : nullptr, &guide, false, resolved.rtv.Get(),
             response.rtv.Get());
        Draw(filterDiffuse_.Get(), received_, light_.srv.Get(), response.srv.Get(), nullptr, nullptr, &guide);
        Draw(survey_.Get(), next, source, nullptr, nullptr, history ? surface_[current_].srv.Get() : nullptr,
             &guide, false, gloss_.rtv.Get(), sheen_.rtv.Get());
        // All passes share the depth guide. Only the first updates history.
        current_ ^= 1;
        return true;
    }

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
              ID3D11ShaderResourceView* residual, ID3D11ShaderResourceView* protection = nullptr,
              ID3D11ShaderResourceView* surface = nullptr, const NeuralSurfaceGuide* guide = nullptr,
              bool lighting = false, ID3D11RenderTargetView* auxiliary = nullptr,
              ID3D11RenderTargetView* incident = nullptr, ID3D11RenderTargetView* occlusion = nullptr) {
        const D3D11_VIEWPORT viewport{0, 0, static_cast<float>(target.size.width),
                                     static_cast<float>(target.size.height), 0, 1};
        ID3D11RenderTargetView* outputs[] = {target.rtv.Get(), auxiliary, incident, occlusion,
                                             occlusion ? transfer_.rtv.Get() : nullptr,
                                             occlusion ? exchange_.rtv.Get() : nullptr};
        // Light analysis reads the prior grid. First-pass inference
        // separately reads the previous tone and writes the new one.
        const bool useReceiver = occlusion && surface;
        const bool usePrior = shader == projectLights_.Get() && surface;
        const bool resolveSheen = shader == composeV2_.Get() || shader == textureV2_.Get();
        ID3D11ShaderResourceView* resources[] = {source, residual, protection, surface, guide ? guide->flow : nullptr,
                                                guide ? guide->depth : nullptr, guide ? guide->stats : nullptr,
                                                lighting ? surround_.srv.Get() :
                                                    usePrior ? modulation_[current_].srv.Get() :
                                                    shader == textureV2_.Get() ? light_.srv.Get() : nullptr,
                                                lighting && haveProjection_ ? projected_.srv.Get() : nullptr,
                                                irradiance_[current_].srv.Get(), radiance_[current_].srv.Get(),
                                                auxiliary ? tone_[current_ ^ 1].srv.Get() : nullptr, ambient_.srv.Get(),
                                                lighting ? gloss_.srv.Get() : nullptr,
                                                lighting ? incident_.srv.Get() : nullptr,
                                                lighting ? occlusion_.srv.Get() : nullptr,
                                                resolveSheen ? sheen_.srv.Get() : nullptr,
                                                lighting ? resolvedTransfer_[current_].srv.Get() : nullptr,
                                                lighting ? exchange_.srv.Get() : nullptr,
                                                (lighting || resolveSheen) ? received_.srv.Get() : nullptr};
        const UINT count = (lighting || resolveSheen) ? 20u : useReceiver ? 10u : usePrior ? 8u : guide ? 7u : surface ? 4u : 3u;
        context_->RSSetViewports(1, &viewport);
        context_->OMSetRenderTargets(occlusion ? 6 : incident ? 3 : auxiliary ? 2 : 1, outputs, nullptr);
        context_->PSSetShader(shader, nullptr, 0);
        context_->PSSetShaderResources(0, count, resources);
        context_->Draw(3, 0);
        ID3D11ShaderResourceView* empty[20]{};
        context_->PSSetShaderResources(0, count, empty);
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
    Target output_, alternate_, residual_, confidence_, protection_;
    NeuralSurfaceGuide guide_{};
    Target surface_[2], light_, surround_, ambient_, projected_, irradiance_[2], radiance_[2], tone_[2];
    Target textureConfidence_, gloss_, incident_, occlusion_, sheen_, transfer_, resolvedTransfer_[2], exchange_, modulation_[2], received_;
    bool haveProjection_ = false;
    uint32_t current_ = 0;
    bool historyValid_ = false;
    RectI historyRect_{};
    DXGI_FORMAT historyFormat_ = DXGI_FORMAT_UNKNOWN;
    uint64_t historySequence_ = 0;
    int64_t historyQpc_ = 0;
    ComPtr<ID3D11Buffer> surfaceCB_;
    ComPtr<ID3D11PixelShader> survey_, gatherLight_, gatherSurround_, gatherIrradiance_, projectLights_, filterDiffuse_;
    ComPtr<ID3D11PixelShader> gatherLightTexture_;
    ComPtr<ID3D11PixelShader> inferV2_, refineV2_, composeV2_, textureV2_;
    ComPtr<ID3D11VertexShader> vertex_;
    ComPtr<ID3D11PixelShader> infer_, compose_, faces_, smooth_;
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
