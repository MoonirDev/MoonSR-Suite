#include "screen_shader.h"

#include "core/log.h"
#include "gpu/gpu_device.h"

#include "g_ps_screen_shader.h"
#include "g_vs_fullscreen.h"

#include <cstring>

namespace moonsr {
namespace {

struct ScreenConstants {
    float contentOrigin[2], contentEnd[2];
    float sourceStep[2], outputInverse[2];
    float pattern, beam, mask, brightness;
    uint32_t preset, bgr;
    float curvature;
    uint32_t padding;
};
static_assert(sizeof(ScreenConstants) == 64);

} // namespace

std::unique_ptr<ScreenShaderPass> ScreenShaderPass::Create(GpuDevice& gpu, std::wstring& error) {
    auto pass = std::make_unique<ScreenShaderPass>();
    pass->context_ = gpu.Context();
    auto* device = gpu.Device();
    HRESULT hr = device->CreateVertexShader(g_vs_fullscreen, sizeof(g_vs_fullscreen), nullptr, &pass->vertex_);
    if (SUCCEEDED(hr)) hr = device->CreatePixelShader(g_ps_screen_shader, sizeof(g_ps_screen_shader), nullptr, &pass->pixel_);
    D3D11_BUFFER_DESC constants{};
    constants.ByteWidth = sizeof(ScreenConstants);
    constants.Usage = D3D11_USAGE_DYNAMIC;
    constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    constants.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (SUCCEEDED(hr)) hr = device->CreateBuffer(&constants, nullptr, &pass->constants_);
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxAnisotropy = 1;
    sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    if (SUCCEEDED(hr)) hr = device->CreateSamplerState(&sampler, &pass->linear_);
    if (FAILED(hr)) {
        error = HrToString(hr);
        return nullptr;
    }
    return pass;
}

ID3D11ShaderResourceView* ScreenShaderPass::ViewFor(ID3D11Texture2D* source) {
    if (!source) return nullptr;
    for (const auto& entry : inputViews_)
        if (entry.source.Get() == source) return entry.view.Get();

    auto& entry = inputViews_[nextInputView_];
    nextInputView_ = (nextInputView_ + 1) % inputViews_.size();
    entry.view.Reset();
    entry.source = source;
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    context_->GetDevice(&device);
    device->CreateShaderResourceView(source, nullptr, &entry.view);
    return entry.view.Get();
}

void ScreenShaderPass::ResetViews() {
    inputViews_ = {};
    nextInputView_ = 0;
}

bool ScreenShaderPass::EnsureScratch(Size output, DXGI_FORMAT format, size_t count) {
    if (output != scratchSize_ || format != scratchFormat_) {
        scratch_ = {};
        scratchSize_ = output;
        scratchFormat_ = format;
    }
    if (scratch_[count - 1].srv) return true;

    Microsoft::WRL::ComPtr<ID3D11Device> device;
    context_->GetDevice(&device);
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = output.width;
    desc.Height = output.height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = format;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    for (size_t i = 0; i < count; ++i) {
        if (scratch_[i].srv) continue;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
        ScratchTarget next;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &texture)) ||
            FAILED(device->CreateRenderTargetView(texture.Get(), nullptr, &next.rtv)) ||
            FAILED(device->CreateShaderResourceView(texture.Get(), nullptr, &next.srv))) return false;
        scratch_[i] = std::move(next);
    }
    return true;
}

bool ScreenShaderPass::DrawStack(ID3D11ShaderResourceView* source, ID3D11RenderTargetView* target, Size output,
                                RectI content, Size capturedGrid, const ScreenShaderStack& stack) {
    if (!source || !target || stack.empty()) return false;
    if (stack.size() == 1) {
        scratch_ = {};
        return Draw(source, target, output, content, capturedGrid, stack.front());
    }
    D3D11_RENDER_TARGET_VIEW_DESC targetDesc{};
    target->GetDesc(&targetDesc);
    if (!EnsureScratch(output, targetDesc.Format, std::min(stack.size() - 1, scratch_.size()))) return false;
    for (size_t i = 0; i < stack.size() - 1; ++i) {
        const auto& intermediate = scratch_[i % scratch_.size()];
        if (!Draw(source, intermediate.rtv.Get(), output, content, capturedGrid, stack[i])) return false;
        source = intermediate.srv.Get();
    }
    return Draw(source, target, output, content, capturedGrid, stack.back());
}

bool ScreenShaderPass::Draw(ID3D11ShaderResourceView* source, ID3D11RenderTargetView* target, Size output,
                            RectI content, Size capturedGrid, const ScreenShaderSettings& settings) {
    if (!source || !target || output.Empty() || content.Empty() || settings.preset == ScreenShaderPreset::Off)
        return false;
    const Size grid = settings.manualGrid.Empty() ? capturedGrid : settings.manualGrid;
    if (grid.Empty()) return false;

    auto* ctx = context_.Get();
    if (output != lastOutput_ || grid != lastGrid_ || content != lastContent_ || settings != lastSettings_) {
        const ScreenConstants data{
            {static_cast<float>(content.left), static_cast<float>(content.top)},
            {static_cast<float>(content.right), static_cast<float>(content.bottom)},
            {static_cast<float>(grid.width) / content.Width(), static_cast<float>(grid.height) / content.Height()},
            {1.0f / output.width, 1.0f / output.height},
            settings.pattern * .01f, settings.beam * .01f, settings.mask * .01f, settings.brightness * .01f,
            static_cast<uint32_t>(settings.preset), settings.bgr ? 1u : 0u, settings.curvature * .0012f, 0,
        };
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(ctx->Map(constants_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
        std::memcpy(mapped.pData, &data, sizeof(data));
        ctx->Unmap(constants_.Get(), 0);
        lastOutput_ = output;
        lastGrid_ = grid;
        lastContent_ = content;
        lastSettings_ = settings;
    }

    const D3D11_VIEWPORT viewport{0, 0, static_cast<float>(output.width), static_cast<float>(output.height), 0, 1};
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->RSSetState(nullptr);
    ctx->RSSetViewports(1, &viewport);
    ctx->OMSetBlendState(nullptr, nullptr, 0xffffffff);
    ctx->OMSetRenderTargets(1, &target, nullptr);
    ctx->VSSetShader(vertex_.Get(), nullptr, 0);
    ctx->GSSetShader(nullptr, nullptr, 0);
    ctx->PSSetShader(pixel_.Get(), nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, constants_.GetAddressOf());
    ctx->PSSetSamplers(0, 1, linear_.GetAddressOf());
    ctx->PSSetShaderResources(0, 1, &source);
    ctx->Draw(3, 0);
    ID3D11ShaderResourceView* none = nullptr;
    ctx->PSSetShaderResources(0, 1, &none);
    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    return true;
}

} // namespace moonsr
