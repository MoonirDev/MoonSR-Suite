// moonsr_remote_fg_bench: frame generation on a second GPU through the engine's own wrapper (RemoteFrameGenerator).
//
//   moonsr_remote_fg_bench --main <name> --remote <name> [--size w h] [--flow f,...] [--iterations n] [--realtime] [--precise]
//       [--local] [--draw-main] [--multi n] [--lag n] [--pace ms] [--hardware] [--fast]
//
// Content: a shifting pattern uploaded to the main GPU once, so every pair has motion. For each flow scale:
//   serial    : PushFrame + Interpolate(0.5) + a wait until the main GPU has the generated frame (latency of one pair)
//   sustained : the same without waiting, two pairs in flight, as fast as possible (pairs per second = generated fps)
//   remote GPU: timestamps on the remote device around PushFrame + Interpolate of the LOCAL generator, for reference
#include "core/log.h"
#include "engine/gpu_priority.h"
#include "engine/remote_stages.h"
#include "framegen/frame_generator.h"
#include "gpu/gpu_device.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace moonsr;
using Microsoft::WRL::ComPtr;

namespace {
constexpr int kFrames = 8;

ComPtr<ID3D11Texture2D> Tex(GpuDevice& g, uint32_t w, uint32_t h, const uint32_t* data) {
    D3D11_TEXTURE2D_DESC d{};
    d.Width = w;
    d.Height = h;
    d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    D3D11_SUBRESOURCE_DATA s{data, w * 4, 0};
    ComPtr<ID3D11Texture2D> t;
    g.Device()->CreateTexture2D(&d, data ? &s : nullptr, &t);
    return t;
}

std::unique_ptr<GpuDevice> Open(const std::wstring& name) {
    std::wstring error;
    for (const auto& a : GpuDevice::EnumerateAdapters())
        if (!a.isSoftware && a.name.find(name) != std::wstring::npos) return GpuDevice::Create(&a.luid, error);
    return nullptr;
}

// Smooth value noise with several octaves: has texture at every scale, shifted per frame.
uint32_t Pixel(float x, float y) {
    float v = 0, amp = 0.5f;
    for (int o = 0; o < 4; ++o) {
        const float fx = x / float(64 >> o), fy = y / float(64 >> o);
        const int ix = int(std::floor(fx)), iy = int(std::floor(fy));
        auto h = [&](int a, int b) {
            uint32_t k = uint32_t(a) * 0x9E3779B1u ^ uint32_t(b) * 0x85EBCA77u ^ uint32_t(o) * 0xC2B2AE3Du;
            k ^= k >> 15;
            k *= 0x2C1B3C6Du;
            k ^= k >> 13;
            return float(k & 0xFFFF) / 65535.0f;
        };
        const float tx = fx - float(ix), ty = fy - float(iy);
        const float top = h(ix, iy) + (h(ix + 1, iy) - h(ix, iy)) * tx;
        const float bot = h(ix, iy + 1) + (h(ix + 1, iy + 1) - h(ix, iy + 1)) * tx;
        v += amp * (top + (bot - top) * ty);
        amp *= 0.5f;
    }
    const uint32_t c = uint32_t(std::clamp(v, 0.0f, 1.0f) * 255.0f);
    return 0xFF000000u | c << 16 | (c * 3 / 4) << 8 | c / 2;
}

bool WaitGpu(GpuDevice& g, ID3D11Query* q) {
    g.Context()->End(q);
    g.Context()->Flush();
    const int64_t t0 = QpcNow();
    BOOL done = FALSE;
    while (g.Context()->GetData(q, &done, sizeof(done), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) {
        if (QpcToMs(QpcNow() - t0) > 4000) return false;
        YieldProcessor();
    }
    return true;
}
double Med(std::vector<double> v, double p = 0.5) {
    std::sort(v.begin(), v.end());
    return v.empty() ? 0 : v[std::min(v.size() - 1, size_t(double(v.size()) * p))];
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    InitLog(L"remote_fg_bench.log");
    std::wstring mainName = L"5060", remoteName = L"A400";
    uint32_t w = 1920, h = 1080;
    int n = 200;
    bool realtime = false, local = false, precise = false, drawOnMain = false, hardware = false, fast = false;
    int multi = 2; // frames per real frame
    int lag = 0; // sustained: wait for the pair `lag` behind (0 = only the links limit the queue)
    double paceMs = 0;
    std::vector<float> flows{0.25f, 0.5f, 0.7f};
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--main") mainName = argv[++i];
        else if (a == L"--remote") remoteName = argv[++i];
        else if (a == L"--size") { w = _wtoi(argv[++i]); h = _wtoi(argv[++i]); }
        else if (a == L"--iterations") n = _wtoi(argv[++i]);
        else if (a == L"--realtime") realtime = true;
        else if (a == L"--local") local = true; // generator directly on the main device, no transfers
        else if (a == L"--precise") precise = true;
        else if (a == L"--draw-main") drawOnMain = true; // generated frames on the main GPU
        else if (a == L"--hardware") hardware = true; // FrameGenSettings::hardwareAcceleration
        else if (a == L"--fast") fast = true; // with --local: the search of the remote generators
        else if (a == L"--multi") multi = _wtoi(argv[++i]);
        else if (a == L"--lag") lag = _wtoi(argv[++i]);
        else if (a == L"--pace") paceMs = _wtof(argv[++i]);
        else if (a == L"--flow") {
            flows.clear();
            std::wstring s = argv[++i];
            for (size_t p = 0; p < s.size();) {
                const size_t c = s.find(L',', p);
                flows.push_back(float(_wtof(s.substr(p, c - p).c_str())));
                p = c == std::wstring::npos ? s.size() : c + 1;
            }
        }
    }
    auto main = Open(mainName), remote = Open(remoteName);
    if (!main || !remote) return 1;
    if (realtime) {
        RaiseGpuPriority(main->Device());
        RaiseGpuPriority(remote->Device());
    }
    ComPtr<ID3D11Texture2D> src[kFrames];
    std::vector<uint32_t> px(size_t(w) * h);
    for (int k = 0; k < kFrames; ++k) {
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) px[size_t(y) * w + x] = Pixel(float(x) + 7.0f * k, float(y) + 2.0f * k);
        src[k] = Tex(*main, w, h, px.data());
    }
    auto out = Tex(*main, w, h, nullptr);
    ComPtr<ID3D11RenderTargetView> rtv;
    main->Device()->CreateRenderTargetView(out.Get(), nullptr, &rtv);
    D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT, 0};
    ComPtr<ID3D11Query> q;
    main->Device()->CreateQuery(&qd, &q);
    const RectI rect{0, 0, int32_t(w), int32_t(h)};
    std::printf("%ls -> %ls  %ux%u  %d pairs\n", main->Info().name.c_str(), remote->Info().name.c_str(), w, h, n);
    for (float flow : flows) {
        std::wstring error;
        auto fg = local ? FrameGenerator::Create(*main, error) : CreateRemoteFrameGenerator(*main, *remote, drawOnMain, error);
        if (!fg) return 1;
        FrameGenSettings s;
        s.quality = FrameGenQuality::Performance;
        s.flowScale = flow;
        s.preciseMotion = precise;
        s.hardwareAcceleration = hardware;
        s.fastSearch = fast;
        fg->SetSettings(s);
        int f = 0;
        auto step = [&](double* push, double* interp) {
            const int64_t t0 = QpcNow();
            bool ok = fg->PushFrame(src[f++ % kFrames].Get(), rect, t0);
            const int64_t t1 = QpcNow();
            for (int k = 1; k < multi; ++k) ok = ok && (f < 2 || fg->Interpolate(float(k) / float(multi), rtv.Get()));
            if (push) *push = QpcToMs(t1 - t0);
            if (interp) *interp = QpcToMs(QpcNow() - t1);
            return ok;
        };
        for (int i = 0; i < 30; ++i) step(nullptr, nullptr);
        if (!WaitGpu(*main, q.Get())) return 2;
        std::vector<double> total, push(n), interp(n), gap;
        for (int i = 0; i < n; ++i) {
            const int64_t t0 = QpcNow();
            if (!step(nullptr, nullptr) || !WaitGpu(*main, q.Get())) return 2;
            total.push_back(QpcToMs(QpcNow() - t0));
        }
        const int64_t t0 = QpcNow();
        int64_t last = t0;
        std::vector<ComPtr<ID3D11Query>> ring(size_t(std::max(lag, 1)));
        for (auto& r : ring) main->Device()->CreateQuery(&qd, &r);
        for (int i = 0; i < n; ++i) {
            if (paceMs > 0)
                while (QpcToMs(QpcNow() - t0) < paceMs * i) YieldProcessor();
            if (lag > 0 && i >= lag) {
                BOOL d = FALSE;
                while (main->Context()->GetData(ring[i % lag].Get(), &d, sizeof(d), 0) != S_OK) YieldProcessor();
            }
            if (!step(&push[i], &interp[i])) return 2;
            if (lag > 0) main->Context()->End(ring[i % lag].Get());
            main->Context()->Flush();
            const int64_t now = QpcNow();
            gap.push_back(QpcToMs(now - last));
            last = now;
        }
        if (!WaitGpu(*main, q.Get())) return 2;
        const double all = QpcToMs(QpcNow() - t0) / n;
        std::printf("flow %.2f  serial %.3f ms (p95 %.3f)  sustained %.3f ms = %.1f generated fps  gap p95 %.3f  CPU push %.3f interp %.3f ms  acceleration %d\n",
                    flow, Med(total), Med(total, 0.95), all, 1000.0 / all, Med(gap, 0.95), Med(push), Med(interp), int(fg->Acceleration()));
        std::fflush(stdout);
    }
    return 0;
}
