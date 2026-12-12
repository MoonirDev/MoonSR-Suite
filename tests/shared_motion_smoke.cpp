#include "capture/capture_source.h"
#include "engine/remote_stages.h"
#include "engine/shared_motion.h"
#include "framegen/frame_generator.h"

#include <wrl/client.h>
#include <DirectXPackedVector.h>
#include <array>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string_view>
#include <vector>

using namespace moonsr;
using Microsoft::WRL::ComPtr;

namespace {
constexpr Size kSize{321, 180};
constexpr RectI kRect{0, 0, kSize.width, kSize.height};

void Check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

ComPtr<ID3D11Texture2D> MakeFrame(GpuDevice& gpu, Size size, unsigned shift, bool flat = false, bool layered = false) {
    std::vector<uint32_t> pixels(size.width * size.height);
    for (unsigned y = 0; y < size.height; ++y) {
        for (unsigned x = 0; x < size.width; ++x) {
            const unsigned layerShift = 4 * shift;
            const bool foreground = layered && x >= 95 + layerShift && x < 220 + layerShift && y >= 43 && y < 143;
            const int src = int(x) - int(foreground ? layerShift : shift);
            const unsigned row = foreground ? y + 49 : y;
            const float wave = std::sin(src * 0.073f + row * 0.219f) + std::cos(src * 0.181f - row * 0.137f) +
                               std::sin(src * 0.097f - row * 0.047f) * std::cos(src * 0.251f + row * 0.111f);
            const auto v = flat ? 255u : static_cast<unsigned>(128.0f + 37.0f * wave);
            pixels[y * size.width + x] = 0xff000000u | (v * 0x010101u);
        }
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = size.width;
    desc.Height = size.height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    const D3D11_SUBRESOURCE_DATA data{pixels.data(), size.width * 4, 0};
    ComPtr<ID3D11Texture2D> texture;
    Check(SUCCEEDED(gpu.Device()->CreateTexture2D(&desc, &data, &texture)), "create colour fixture");
    return texture;
}

template <typename Pixel>
Pixel Read(GpuDevice& gpu, ID3D11Resource* input, DXGI_FORMAT format, unsigned x, unsigned y, unsigned slice = 0) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = format;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> tex;
    Check(SUCCEEDED(gpu.Device()->CreateTexture2D(&desc, nullptr, &tex)), "create staging texture");
    const D3D11_BOX box{x, y, 0, x + 1, y + 1, 1};
    gpu.Context()->CopySubresourceRegion(tex.Get(), 0, 0, 0, 0, input, slice, &box);
    D3D11_MAPPED_SUBRESOURCE map{};
    Check(SUCCEEDED(gpu.Context()->Map(tex.Get(), 0, D3D11_MAP_READ, 0, &map)), "map staging texture");
    const Pixel pixel = *static_cast<const Pixel*>(map.pData);
    gpu.Context()->Unmap(tex.Get(), 0);
    return pixel;
}

ComPtr<ID3D11Resource> Resource(ID3D11ShaderResourceView* view) {
    Check(view != nullptr, "expected shader view");
    ComPtr<ID3D11Resource> resource;
    view->GetResource(&resource);
    return resource;
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        const std::wstring_view requested = argc > 1 ? argv[1] : L"5060";
        const std::wstring_view remoteName = argc > 2 ? argv[2] : L"";
        std::wstring error;
        std::unique_ptr<GpuDevice> gpu, remote;
        for (const auto& adapter : GpuDevice::EnumerateAdapters()) {
            if (!gpu && adapter.name.find(requested) != std::wstring::npos)
                gpu = GpuDevice::Create(&adapter.luid, error);
            if (!remote && !remoteName.empty() && adapter.name.find(remoteName) != std::wstring::npos)
                remote = GpuDevice::Create(&adapter.luid, error);
        }
        Check(gpu != nullptr, "open requested GPU");
        Check(remoteName.empty() || remote, "open requested remote GPU");
        wprintf(L"Adapter: %ls\n", gpu->Info().name.c_str());
        SharedMotion motion(*gpu);
        auto fg = FrameGenerator::Create(*gpu, error, true);
        auto remoteFg = remote ? CreateRemoteFrameGenerator(*gpu, *remote, false, error, nullptr, true) : nullptr;
        Check(!remote || remoteFg, "create remote shared-motion generator");
        auto history = MotionEstimator::CreateFrameHistory(*gpu, error);
        Check(fg && history, "create external-motion consumers");
        FrameGenSettings settings;
        settings.hudProtection = false;
        const auto step = QpcFrequency() / 30;
        CapturedFrame frame;
        frame.contentRect = kRect;
        frame.textureSize = kSize;
        auto push = [&](ID3D11Texture2D* texture, int64_t qpc, uint64_t sequence) {
            frame.texture = texture;
            frame.captureQpc = qpc;
            frame.sequence = sequence;
            motion.Push(frame, settings, true);
            const auto sample = motion.ForStage(*gpu, kSize, false);
            Check(fg->PushFrameWithMotion(texture, kRect, qpc, sample), "submit colour to generator");
            if (remoteFg) {
                const auto peer = motion.ForStage(*remote, kSize, false);
                Check(peer.field.valid == sample.field.valid && remoteFg->PushFrameWithMotion(texture, kRect, qpc, peer),
                      "submit colour and transfer motion to the remote generator");
            }
            return sample;
        };
        auto a = MakeFrame(*gpu, kSize, 0);
        auto b = MakeFrame(*gpu, kSize, 8);
        auto c = MakeFrame(*gpu, kSize, 16);
        Check(!push(a.Get(), step, 1).field.valid, "first capture has no pair");
        const auto pair = push(b.Get(), 2 * step, 3);
        Check(pair.field.valid && pair.pair.prevQpc == step && fg->PairInfo().valid,
              "pair continuity across a dropped capture");
        Check(motion.ForStage(*gpu, kSize, false).field.flow == pair.field.flow, "same-size consumers reuse the view");
        Check(history->PushFrameWithMotion(b.Get(), kRect, 2 * step, pair) && !history->MotionField().valid,
              "a newly enabled stage cannot consume motion with missing colour history");
        Check(motion.DepthForStage(*gpu).current && !motion.DepthForStage(*gpu).previous, "depth bootstraps once");
        const Size stretched{2 * kSize.width, 3 * kSize.height};
        const auto stretchedPair = motion.ForStage(*gpu, stretched, false);
        Check(stretchedPair.field.valid && stretchedPair.field.flow != pair.field.flow, "adapt the field for stretch");
        Check(stretchedPair.field.stats == pair.field.stats && stretchedPair.field.sceneCutIndex == pair.field.sceneCutIndex,
              "local resize preserves the capture's GPU cut flag");
        Check(motion.ForStage(*gpu, stretched, false).field.flow == stretchedPair.field.flow, "cache the adapted view");
        const auto v = Read<std::array<float, 4>>(*gpu, Resource(stretchedPair.field.flow).Get(),
            DXGI_FORMAT_R32G32B32A32_FLOAT, stretchedPair.field.cells.width / 2, stretchedPair.field.cells.height / 2, 1);
        Check(std::abs(v[0] + 16.0f) < 2.0f && std::abs(v[1]) < 2.0f, "stretched backward vectors use stage pixels");
        auto* guide = motion.NeuralGuide(0.75f, 0.25f, true);
        const auto phases = Read<std::array<float, 4>>(*gpu, guide, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 2 * pair.field.cells.height);
        Check(phases[0] == 0.75f && phases[1] == 0.25f, "bridge gets presentation phases from the same pair");
        auto out = MakeFrame(*gpu, kSize, 0);
        ComPtr<ID3D11RenderTargetView> rtv;
        Check(SUCCEEDED(gpu->Device()->CreateRenderTargetView(out.Get(), nullptr, &rtv)) && fg->Interpolate(0.5f, rtv.Get()),
              "interpolate with the shared field");
        ComPtr<ID3D11ShaderResourceView> previousRemoteDepth;
        if (remoteFg) {
            previousRemoteDepth = motion.DepthForStage(*remote).current;
            Check(remoteFg->Interpolate(0.5f, rtv.Get()) && previousRemoteDepth,
                  "interpolate and make depth available on another GPU");
        }
        const auto third = push(c.Get(), 3 * step, 4);
        Check(history->PushFrameWithMotion(c.Get(), kRect, 3 * step, third) && history->MotionField().valid,
              "a stage uses the capture pair after matching its previous frame");
        Check(motion.DepthForStage(*gpu).previous, "previous depth aligns with the flow pair");
        if (remoteFg) {
            const auto remoteDepth = motion.DepthForStage(*remote);
            Check(remoteDepth.current && remoteDepth.previous == previousRemoteDepth.Get(),
                  "remote depth history reuses the previous capture's upload");
        }
        auto cut = MakeFrame(*gpu, kSize, 0, true);
        const auto cutPair = push(cut.Get(), 4 * step, 5);
        Check(cutPair.field.valid, "cut pair supplies GPU cut flag");
        auto depth = Resource(motion.DepthForStage(*gpu).current);
        const auto d = Read<std::array<uint16_t, 4>>(*gpu, depth.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT, 5, 5);
        Check(d == std::array<uint16_t, 4>{}, "cut clears shared depth");
        if (remoteFg) {
            Check(remoteFg->Interpolate(0.75f, rtv.Get()) &&
                  Read<uint32_t>(*gpu, out.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, 50, 50) == 0xffffffffu,
                  "transported cut selects the nearer real frame");
        }
        Check(fg->Interpolate(0.75f, rtv.Get()) &&
              Read<uint32_t>(*gpu, out.Get(), DXGI_FORMAT_B8G8R8A8_UNORM, 50, 50) == 0xffffffffu,
              "cut selects the nearer real frame");
        Check(!push(a.Get(), 40 * step, 6).field.valid && !fg->PairInfo().valid && !motion.DepthForStage(*gpu).current,
              "capture gap clears shared history");
        motion.Reset();
        settings.hudProtection = true;
        MotionSample layered;
        for (unsigned i = 0; i < 4; ++i) {
            auto image = MakeFrame(*gpu, kSize, i * 2, false, true);
            layered = push(image.Get(), (41 + i) * step, 7 + i);
        }
        auto rawDepth = Resource(motion.DepthForStage(*gpu).current);
        const auto& field = layered.field;
        const auto foregroundDepth = Read<std::array<uint16_t, 4>>(*gpu, rawDepth.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT,
            static_cast<unsigned>(179 / field.cellSizePx), static_cast<unsigned>(90 / field.cellSizePx));
        const auto backgroundDepth = Read<std::array<uint16_t, 4>>(*gpu, rawDepth.Get(), DXGI_FORMAT_R16G16B16A16_FLOAT,
            static_cast<unsigned>(52 / field.cellSizePx), static_cast<unsigned>(90 / field.cellSizePx));
        using DirectX::PackedVector::XMConvertHalfToFloat;
        Check(XMConvertHalfToFloat(foregroundDepth[1]) > 0.5f &&
              XMConvertHalfToFloat(foregroundDepth[0]) - XMConvertHalfToFloat(backgroundDepth[0]) > 0.2f,
              "shared depth identifies the faster foreground plane");
        Check(motion.ForStage(*gpu, kSize, true).field.staticMask &&
              (!remote || motion.ForStage(*remote, kSize, true).field.staticMask), "the HUD mask is shared when requested");
        puts("Shared motion and depth smoke passed.");
        return 0;
    } catch (const std::exception& e) {
        fprintf(stderr, "Shared motion and depth smoke failed: %s\n", e.what());
        return 1;
    }
}
