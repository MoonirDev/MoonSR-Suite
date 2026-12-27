// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "resources.h"
#include "third_party/graph.hpp"
#include <wrl/client.h>
#include <bit>
#include <span>

namespace lossless {
using Microsoft::WRL::ComPtr;
using fg4::Extent;
using fg4::Ids;
using fg4::Plan;
using SRV = ID3D11ShaderResourceView;
using UAV = ID3D11UnorderedAccessView;
constexpr auto rgba = DXGI_FORMAT_R8G8B8A8_UNORM, fp = DXGI_FORMAT_R16G16B16A16_FLOAT;
constexpr int source = Plan::source, output = Plan::output, previous = -4, empty = -1;
inline void Check(HRESULT hr) { if (FAILED(hr)) throw hr; }
struct Image {
    ComPtr<SRV> srv;
    ComPtr<UAV> uav;
    Extent size;
};
struct Constants {
    UINT v[32]{};
    void Float(int i, float x) { v[i] = std::bit_cast<UINT>(x); }
};
struct Compute {
    Config cfg;
    Extent size, dest;
    ID3D11Device* dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11ComputeShader> kernels[433];
    ComPtr<ID3D11SamplerState> black, white, clamp, point;
    ComPtr<ID3D11Buffer> cb, aux;
    std::vector<Image> images;
    Image result;
    SRV *now = nullptr, *old = nullptr;
    bool seeded = false;

    explicit Compute(ID3D11Device* d, Config c) : cfg(c), size{int(c.input.width), int(c.input.height)},
        dest{int(c.output.width), int(c.output.height)}, dev(d) {
        dev->GetImmediateContext(&ctx);
        D3D11_SAMPLER_DESC desc{};
        desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
        desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_BORDER;
        Check(dev->CreateSamplerState(&desc, &black));
        for (auto& x : desc.BorderColor) x = 1;
        Check(dev->CreateSamplerState(&desc, &white));
        desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        Check(dev->CreateSamplerState(&desc, &clamp));
        desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        Check(dev->CreateSamplerState(&desc, &point));
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = sizeof(Constants);
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        Check(dev->CreateBuffer(&bd, nullptr, &cb));
        Check(dev->CreateBuffer(&bd, nullptr, &aux));
        result = Make(dest, rgba);
    }
    virtual ~Compute() = default;
    virtual void Render(float t, bool pair) = 0;
    Image Make(Extent s, DXGI_FORMAT format) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = s.w;
        td.Height = s.h;
        td.ArraySize = td.MipLevels = td.SampleDesc.Count = 1;
        td.Format = format;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        ComPtr<ID3D11Texture2D> tex;
        Check(dev->CreateTexture2D(&td, nullptr, &tex));
        Image img;
        img.size = s;
        Check(dev->CreateShaderResourceView(tex.Get(), nullptr, &img.srv));
        Check(dev->CreateUnorderedAccessView(tex.Get(), nullptr, &img.uav));
        return img;
    }
    int Add(Extent s, DXGI_FORMAT f = rgba) {
        images.push_back(Make(s, f));
        return int(images.size()) - 1;
    }
    Ids Group(int n, Extent s, DXGI_FORMAT f = rgba) {
        Ids ids;
        while (n--) ids.push_back(Add(s, f));
        return ids;
    }
    void Load(int id) {
        if (kernels[id]) return;
        const auto& b = Installed().blobs[id];
        Check(dev->CreateComputeShader(b.data(), b.size(), nullptr, &kernels[id]));
    }
    void Bind(const Constants& data, const Constants* second = nullptr) {
        ctx->UpdateSubresource(cb.Get(), 0, nullptr, &data, 0, 0);
        if (second) ctx->UpdateSubresource(aux.Get(), 0, nullptr, second, 0, 0);
        ID3D11Buffer* buffers[] = {cb.Get(), second ? aux.Get() : nullptr};
        ctx->CSSetConstantBuffers(0, 2, buffers);
    }
    void Dispatch(int id, std::span<const int> reads, std::span<const int> writes, Extent groups,
                  ID3D11SamplerState* sampler = nullptr) {
        Load(id);
        SRV* inputs[20]{};
        UAV* outputs[8]{};
        if (reads.size() > std::size(inputs) || writes.size() > std::size(outputs)) throw E_INVALIDARG;
        for (size_t i = 0; i < reads.size(); ++i) {
            const int r = reads[i];
            inputs[i] = r == source ? now : r == previous ? old : r == empty ? nullptr : images.at(r).srv.Get();
        }
        for (size_t i = 0; i < writes.size(); ++i)
            outputs[i] = (writes[i] == output ? result : images.at(writes[i])).uav.Get();
        ID3D11SamplerState* ss[] = {sampler ? sampler : black.Get(), clamp.Get()};
        ctx->CSSetSamplers(0, 2, ss);
        ctx->CSSetShader(kernels[id].Get(), nullptr, 0);
        ctx->CSSetShaderResources(0, UINT(std::size(inputs)), inputs);
        ctx->CSSetUnorderedAccessViews(0, 8, outputs, nullptr);
        ctx->Dispatch(groups.w, groups.h, 1);
        // Unbind before swapping the read and write roles of scratch images.
        static SRV* noInputs[20]{};
        static UAV* noOutputs[8]{};
        ctx->CSSetShaderResources(0, UINT(std::size(noInputs)), noInputs);
        ctx->CSSetUnorderedAccessViews(0, 8, noOutputs, nullptr);
    }
    void Run(int id, const Ids& reads, const Ids& writes, int block = 8, ID3D11SamplerState* sampler = nullptr) {
        auto s = writes[0] == output ? dest : images.at(writes[0]).size;
        Dispatch(id, reads, writes, s.divided(block, block), sampler);
    }
    void Finish() {
        ID3D11SamplerState* samplers[2]{};
        ID3D11Buffer* buffers[2]{};
        ctx->CSSetSamplers(0, 2, samplers);
        ctx->CSSetConstantBuffers(0, 2, buffers);
        ctx->CSSetShader(nullptr, nullptr, 0);
        old = now = nullptr;
    }
};
} // namespace lossless
