// Uses only a locally installed copy and synthetic frames. No capture, game or network required.
#include "engine/remote_stages.h"
#include "upscale/scale_pass.h"

#include <cmath>
#include <cstdio>
#include <stdexcept>

using namespace moonsr;
using Microsoft::WRL::ComPtr;
namespace {
void Expect(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

struct Surface {
    ComPtr<ID3D11Texture2D> image;
    ComPtr<ID3D11RenderTargetView> target;
    Size size;
    Surface(GpuDevice& gpu, Size s) : size(s) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = s.width; desc.Height = s.height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        Expect(SUCCEEDED(gpu.Device()->CreateTexture2D(&desc, nullptr, &image)), "texture");
        Expect(SUCCEEDED(gpu.Device()->CreateRenderTargetView(image.Get(), nullptr, &target)), "rtv");
    }
    void Draw(GpuDevice& gpu, int centre) {
        std::vector<unsigned> pixels(size.width * size.height, 0xff101010);
        for (int y = 92; y < 164; ++y)
            for (int x = centre-36; x < centre+36; ++x)
                pixels[y * size.width + x] = ((x-centre+y) & 8) ? 0xffe0c070 : 0xffffe090;
        gpu.Context()->UpdateSubresource(image.Get(), 0, nullptr, pixels.data(), size.width*4, 0);
    }
    double Centre(GpuDevice& gpu) const {
        D3D11_TEXTURE2D_DESC desc{};
        image->GetDesc(&desc);
        desc.BindFlags = 0;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> read;
        Expect(SUCCEEDED(gpu.Device()->CreateTexture2D(&desc, nullptr, &read)), "staging");
        auto ctx = gpu.Context();
        ctx->CopyResource(read.Get(), image.Get());
        D3D11_MAPPED_SUBRESOURCE m{};
        Expect(SUCCEEDED(ctx->Map(read.Get(), 0, D3D11_MAP_READ, 0, &m)), "readback");
        double sum = 0, xsum = 0, colour = 0;
        for (UINT y = 0; y < size.height; ++y) {
            auto p = static_cast<const BYTE*>(m.pData) + y*m.RowPitch;
            for (UINT x = 0; x < size.width; ++x, p += 4) {
                double w = std::max(0, int(p[2])-48);
                sum += w;
                xsum += (x+.5)*w;
                colour += (p[2]-p[0])*w;
            }
        }
        ctx->Unmap(read.Get(), 0);
        const double area = sum / size.width / size.height;
        if (!(area > 4 && area < 17 && colour > 35*sum)) std::printf(" area %.2f red %.1f x %.2f", area, colour/sum, xsum/sum);
        Expect(area > 4 && area < 17 && colour > 35*sum, "invalid foreground, coverage or channel order");
        return xsum / sum;
    }
};

void Generate(GpuDevice& gpu, FrameGenerator& fg, Surface& src, Surface& dst, ls::Model model, float scale) {
    FrameGenSettings s;
    s.model = model;
    s.flowScale = scale;
    fg.Reset();
    fg.SetSettings(s);
    for (int i = 0; i < 3; ++i) {
        src.Draw(gpu, 150+12*i);
        Expect(fg.PushFrame(src.image.Get(), {0,0,400,256}, 100+i), "push");
        if (!i) { Expect(!fg.PairInfo().valid, "reset"); continue; }
        Expect(fg.PairInfo().valid, "pair");
        double last = 0;
        for (float t : {.25f,1.f/3,.5f,2.f/3,.75f}) {
            if (model == ls::FG1 && t != .5f) continue;
            Expect(fg.Interpolate(t, dst.target.Get()) && !fg.LosslessFallback(), "frame generation fallback");
            double x = dst.Centre(gpu);
            std::printf(" %.2f", x);
            Expect(x > last && std::abs(x-(150+12*(i-1+t))) < 3.0, "motion or phase");
            last = x;
        }
    }
}
}

int main(int argc, char** argv) try {
    if (ls::Available(ls::FG4) || ls::Available(ls::LS1) || GetModuleHandleW(L"MoonSR_Lossless.dll")) return 1;
    ls::SetEnabled(true);
    if (argc > 1 && std::string_view(argv[1]) == "--absent") {
        for (unsigned id = 1; id <= ls::Nearest; ++id) Expect(!ls::Available(ls::Model(id)), "unexpected model");
        return 0;
    }
    std::wstring error;
    auto device = GpuDevice::Create(nullptr, error);
    Expect(bool(device), "GPU creation");
    auto& gpu = *device;
    auto fg = FrameGenerator::Create(gpu, error);
    auto up = ScalePass::Create(gpu, error);
    Expect(fg && up, "stage creation");
    Surface src(gpu, {400,256}), out(gpu, {400,256}), scaled(gpu, {800,512});
    int failed = 0, tested = 0;
    auto check = [&](auto test) {
        ++tested;
        try { test(); std::puts(" OK"); }
        catch (const std::exception& e) { ++failed; std::printf(" FAILED %s\n", e.what()); }
    };
    for (auto m : {ls::FG4, ls::FG3, ls::FG3Fast, ls::FG2, ls::FG2Fast, ls::FG1}) {
        if (!ls::Available(m)) continue;
        for (float scale : {1.f,.5f}) {
            std::printf("%ls %.1f", ls::Name(m), scale);
            check([&]{ Generate(gpu, *fg, src, out, m, scale); });
        }
    }
    src.Draw(gpu, 150);
    for (auto& desc : ScalePass::ListScalers()) {
        if (!desc.available || desc.kind < ScalerKind::LosslessLS1) continue;
        std::printf("scale %u", unsigned(desc.kind));
        check([&]{
            ScaleSettings s;
            s.scaler = desc.kind;
            Expect(up->Render(src.image.Get(), {0,0,400,256}, scaled.target.Get(), scaled.size, s) &&
                   !up->LosslessFallback(), "scaler fallback");
            auto x = scaled.Centre(gpu);
            std::printf(" %.2f", x);
            Expect(std::abs(x-300)<3, "scaled position");
        });
    }
    if (argc > 1 && std::string_view(argv[1]) == "--remote") {
        for (const auto& a : GpuDevice::EnumerateAdapters()) {
            if (a.isSoftware || (a.luid.HighPart == gpu.Info().luid.HighPart && a.luid.LowPart == gpu.Info().luid.LowPart)) continue;
            std::printf("remote %ls", a.name.c_str());
            check([&]{
                auto other = GpuDevice::Create(&a.luid, error);
                Expect(bool(other), "remote device");
                auto remote = CreateRemoteFrameGenerator(gpu, *other, false, error);
                Expect(bool(remote), "remote generator");
                Generate(gpu, *remote, src, out, ls::Available(ls::FG4) ? ls::FG4 : ls::FG3, .5f);
            });
        }
    }
    if (ls::Available(ls::LS1)) {
        std::printf("crop, letterbox, disabled and native switch");
        check([&]{
            Surface canvas(gpu, {800, 600});
            src.Draw(gpu, 150);
            ScaleSettings s;
            s.scaler = ScalerKind::LosslessLS1;
            RectI rect{};
            auto render = [&] {
                Expect(up->Render(src.image.Get(), {20,8,380,248}, canvas.target.Get(), canvas.size, s, &rect) &&
                       !up->LosslessFallback(), "crop render");
                Expect(rect == ScalePass::ComputeDestRect({360,240}, canvas.size, s.enabled ? s.fit : FitMode::Native),
                       "destination bounds");
            };
            render();
            double expected = rect.left + 130.0*rect.Width()/360;
            Expect(std::abs(canvas.Centre(gpu)-expected)<2, "crop position");
            s.enabled = false;
            render();
            s.enabled = true;
            s.scaler = ScalerKind::Bilinear;
            render();
            Expect(std::abs(canvas.Centre(gpu)-expected)<2, "native position");
        });
    }
    std::printf("MoonSR after LSFG");
    check([&]{
        FrameGenSettings s;
        fg->SetSettings(s);
        fg->Reset();
        for (int i : {0,1}) {
            src.Draw(gpu, 150+i*4);
            Expect(fg->PushFrame(src.image.Get(), {0,0,400,256}, i+1), "native push");
        }
        Expect(fg->Interpolate(.5f, out.target.Get()) && !fg->LosslessFallback(), "native interpolation");
        Expect(std::abs(out.Centre(gpu)-152)<3, "native centre");
    });
    std::printf("%d checks, %d failures\n", tested, failed);
    return failed || tested == 1;
} catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
