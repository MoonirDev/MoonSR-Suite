// moonsr_remote_fg_smoke: the split remote generator (analysis on GPU B, interpolation on GPU A) against the same frames
// processed entirely on GPU B (drawOnMain = false) and entirely on GPU A, for every ordered pair of hardware adapters.
//
// Content: textured panning scene with a static overlay and a scene cut. Steps: several pairs at several phases, settings
// changes (flow scale, precise motion, HUD protection off/on), reset, resize, cropped input, a pushed pair that is never
// interpolated, Interpolate before a pair exists. Real frames must be bit-identical everywhere. Generated frames must
// match "all on B" or "all on A" bit for bit when A and B are from the same vendor; otherwise the largest difference is
// reported and the mean must stay below 0.5 levels (different GPUs round differently). Every generated frame must differ
// from both real frames (a stale or copied frame fails), except after a cut.
#include "core/log.h"
#include "engine/remote_stages.h"
#include "framegen/frame_generator.h"
#include "gpu/gpu_device.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace moonsr;
using Microsoft::WRL::ComPtr;
using Image = std::vector<uint32_t>;

namespace {
uint32_t Hash(uint32_t k) {
    k ^= k >> 15;
    k *= 0x2C1B3C6Du;
    k ^= k >> 12;
    k *= 0x297A2D39u;
    return k ^ k >> 15;
}
float Noise(float x, float y, uint32_t seed) {
    float v = 0, amp = 0.5f;
    for (int o = 0; o < 3; ++o) {
        const float fx = x / float(32 >> o), fy = y / float(32 >> o);
        const int ix = int(std::floor(fx)), iy = int(std::floor(fy));
        const auto h = [&](int a, int b) { return float(Hash(uint32_t(a) * 73856093u ^ uint32_t(b) * 19349663u ^ seed * 83492791u ^ uint32_t(o)) & 0xFFFF) / 65535.0f; };
        const float tx = fx - float(ix), ty = fy - float(iy);
        v += amp * ((h(ix, iy) * (1 - tx) + h(ix + 1, iy) * tx) * (1 - ty) + (h(ix, iy + 1) * (1 - tx) + h(ix + 1, iy + 1) * tx) * ty);
        amp *= 0.5f;
    }
    return v;
}
Image Scene(uint32_t w, uint32_t h, int frame, uint32_t seed) {
    Image p(size_t(w) * h);
    const bool dark = seed == 9; // the other scene is also darker and inverted: an unmistakable cut
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t c = uint32_t(255.0f * std::clamp(Noise(float(x) + 5.3f * frame, float(y) + 1.7f * frame, seed), 0.0f, 1.0f));
            if (dark) c = (255 - c) / 3;
            uint32_t v = c << 16 | (c * 7 / 8) << 8 | (255 - c);
            if (x > w / 16 && x < w / 4 && y > h * 3 / 4 && y < h * 7 / 8) v = ((x / 6 + y / 6) & 1) ? 0xF0F0F0 : 0x202020; // HUD
            p[size_t(y) * w + x] = 0xFF000000u | v;
        }
    return p;
}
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
Image Read(GpuDevice& g, ID3D11Texture2D* t) {
    D3D11_TEXTURE2D_DESC d;
    t->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = d.MiscFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> s;
    g.Device()->CreateTexture2D(&d, nullptr, &s);
    g.Context()->CopyResource(s.Get(), t);
    D3D11_MAPPED_SUBRESOURCE m;
    Image p;
    if (FAILED(g.Context()->Map(s.Get(), 0, D3D11_MAP_READ, 0, &m))) return p;
    p.resize(size_t(d.Width) * d.Height);
    for (uint32_t y = 0; y < d.Height; ++y)
        memcpy(&p[size_t(y) * d.Width], static_cast<const char*>(m.pData) + size_t(y) * m.RowPitch, d.Width * 4);
    g.Context()->Unmap(s.Get(), 0);
    return p;
}

struct Step {
    enum Kind { Push, Interp, Settings, Reset, Real } kind;
    int frame = 0;
    uint32_t w = 0, h = 0, seed = 0;
    RectI crop{};
    float t = 0;
    FrameGenSettings s{};
};
struct Result {
    bool ok = false;
    Image img;
};

std::vector<Result> Run(GpuDevice& g, FrameGenerator& fg, const std::vector<Step>& steps) {
    std::vector<Result> out;
    for (const Step& s : steps) {
        Result r;
        switch (s.kind) {
        case Step::Settings: { // remote generators set fastSearch themselves; the local reference must match
            FrameGenSettings x = s.s;
            x.fastSearch = true;
            fg.SetSettings(x);
            r.ok = true;
            break;
        }
        case Step::Reset: fg.Reset(); r.ok = true; break;
        case Step::Push: {
            const Image p = Scene(s.w, s.h, s.frame, s.seed);
            auto t = Tex(g, s.w, s.h, p.data());
            r.ok = fg.PushFrame(t.Get(), s.crop.Empty() ? RectI{0, 0, int32_t(s.w), int32_t(s.h)} : s.crop, s.frame + 1);
            break;
        }
        case Step::Interp: {
            const Size f = fg.FrameSize();
            auto t = Tex(g, std::max(1u, f.width), std::max(1u, f.height), nullptr);
            ComPtr<ID3D11RenderTargetView> rtv;
            g.Device()->CreateRenderTargetView(t.Get(), nullptr, &rtv);
            r.ok = fg.Interpolate(s.t, rtv.Get());
            if (r.ok) r.img = Read(g, t.Get());
            break;
        }
        case Step::Real:
            if (ID3D11Texture2D* t = fg.RealFrame(uint32_t(s.frame))) {
                r.ok = true;
                r.img = Read(g, t);
            }
            break;
        }
        out.push_back(std::move(r));
    }
    return out;
}

void Diff(const Image& a, const Image& b, int& mx, double& mean) {
    mx = a.size() == b.size() ? 0 : 999;
    mean = 0;
    for (size_t i = 0; i < std::min(a.size(), b.size()); ++i)
        for (int k = 0; k < 24; k += 8) {
            const int d = std::abs(int(a[i] >> k & 255) - int(b[i] >> k & 255));
            mx = std::max(mx, d);
            mean += d;
        }
    mean /= double(std::max<size_t>(1, a.size() * 3));
}
} // namespace

int main() {
    InitLog(L"remote_fg_smoke.log");
    std::vector<Step> S;
    const uint32_t W = 640, H = 360;
    auto settings = [&](float flow, bool precise, bool hud) {
        Step s{Step::Settings};
        s.s.quality = FrameGenQuality::Performance;
        s.s.flowScale = flow;
        s.s.preciseMotion = precise;
        s.s.hudProtection = hud;
        S.push_back(s);
    };
    int frame = 0, cutFrame = -1;
    auto push = [&](uint32_t w = 640, uint32_t h = 360, uint32_t seed = 1, RectI crop = {}) {
        Step s{Step::Push};
        s.frame = frame++;
        s.w = w;
        s.h = h;
        s.seed = seed;
        s.crop = crop;
        S.push_back(s);
    };
    auto interp = [&](float t) {
        Step s{Step::Interp};
        s.t = t;
        S.push_back(s);
    };
    auto real = [&] {
        for (int i = 0; i < 2; ++i) {
            Step s{Step::Real};
            s.frame = i;
            S.push_back(s);
        }
    };
    settings(0.7f, false, true);
    interp(0.5f); // before any frame
    push();
    interp(0.5f); // before a pair
    for (int i = 0; i < 4; ++i) {
        push();
        interp(0.5f);
        real();
    }
    push(); // a pair that is never interpolated
    push();
    interp(0.25f), interp(0.5f), interp(0.75f);
    cutFrame = frame;
    push(W, H, 9); // scene cut: the nearer real frame, not a blend
    interp(0.25f), interp(0.75f);
    real();
    push(W, H, 9);
    interp(0.5f);
    settings(0.7f, true, true);
    push(W, H, 9), push(W, H, 9);
    interp(0.333f), interp(0.667f);
    settings(0.5f, false, false);
    push(W, H, 9);
    interp(0.5f); // no pair yet with the new settings
    push(W, H, 9);
    interp(0.5f);
    settings(0.25f, false, true); // between pairs: Interpolate of the old pair may follow
    interp(0.5f);
    push(W, H, 9), push(W, H, 9);
    interp(0.5f);
    S.push_back({Step::Reset});
    interp(0.5f);
    push(W, H, 9), push(W, H, 9);
    interp(0.5f);
    real();
    push(801, 449, 9), push(801, 449, 9); // odd size
    interp(0.5f);
    for (int i = 0; i < 3; ++i) push(W, H, 9, RectI{33, 17, 33 + 500, 17 + 301});
    interp(0.5f);
    real();
    settings(1.0f, true, true);
    push(W, H, 9), push(W, H, 9), push(W, H, 9);
    interp(0.5f);

    int failures = 0, pairs = 0;
    std::vector<AdapterInfo> adapters;
    for (auto& a : GpuDevice::EnumerateAdapters())
        if (!a.isSoftware) adapters.push_back(a);
    for (auto& A : adapters)
        for (auto& B : adapters) {
            if (LuidEqual(A.luid, B.luid)) continue;
            std::wstring error;
            auto a = GpuDevice::Create(&A.luid, error), b = GpuDevice::Create(&B.luid, error);
            if (!a || !b) return 2;
            auto full = CreateRemoteFrameGenerator(*a, *b, false, error);
            bool splitOk = false, p1Ok = false, p2Ok = false; // it falls back silently, and this test would then compare the same thing
            auto split = CreateRemoteFrameGenerator(*a, *b, true, error, &splitOk);
            auto local = FrameGenerator::Create(*a, error);
            if (!full || !split || !local) return 3;
            ++pairs;
            const auto rf = Run(*a, *full, S), rs = Run(*a, *split, S), rl = Run(*a, *local, S);
            int cutsOk = 0, cutsSeen = 0, stale = 0, last = -1, expected = 0;
            int exactB = 0, exactA = 0, images = 0, bad = 0, worst = 0, flags = 0;
            double worstMean = 0;
            for (size_t i = 0; i < S.size(); ++i) {
                if (rs[i].ok != rf[i].ok || rs[i].ok != rl[i].ok) {
                    printf("    step %zu kind %d: split %d, all on B %d, all on A %d\n", i, int(S[i].kind), rs[i].ok, rf[i].ok, rl[i].ok);
                    ++flags;
                }
                if (S[i].kind == Step::Push) last = S[i].frame;
                if (S[i].kind == Step::Interp && rl[i].ok) ++expected;
                if (rs[i].img.empty()) continue;
                if (S[i].kind == Step::Interp) {
                    const size_t r = i + 1 + (last == cutFrame && S[i].t < 0.5f ? 1 : 0); // the Real steps that follow, if any
                    if (last == cutFrame) {
                        ++cutsSeen;
                        if (r + 1 < S.size() && S[r].kind == Step::Real && rs[i].img == rs[S[i].t < 0.5f ? r + 1 : r].img) ++cutsOk;
                    } else if (r + 1 < S.size() && S[r].kind == Step::Real && (rs[i].img == rs[r].img || rs[i].img == rs[r + 1].img)) {
                        ++stale;
                    }
                }
                if (S[i].kind == Step::Real) {
                    if (rs[i].img != rl[i].img || rs[i].img != rf[i].img) ++bad;
                    continue;
                }
                ++images;
                const bool eb = rs[i].img == rf[i].img, ea = rs[i].img == rl[i].img;
                exactB += eb;
                exactA += ea;
                int m1, m2;
                double e1, e2;
                Diff(rs[i].img, rf[i].img, m1, e1);
                Diff(rs[i].img, rl[i].img, m2, e2);
                if (e2 < e1) m1 = m2, e1 = e2;
                worst = std::max(worst, m1);
                worstMean = std::max(worstMean, e1);
            }
            // Many pairs in flight without any CPU wait, read back at the end, against the same frames one at a time.
            int wrongInFlight = 0;
            {
                auto p1 = CreateRemoteFrameGenerator(*a, *b, true, error, &p1Ok), p2 = CreateRemoteFrameGenerator(*a, *b, true, error, &p2Ok);
                if (!p1 || !p2) return 3;
                FrameGenSettings ps;
                ps.quality = FrameGenQuality::Performance;
                ps.flowScale = 0.7f;
                p1->SetSettings(ps);
                p2->SetSettings(ps);
                constexpr int kN = 12;
                constexpr uint32_t kW = 1280, kH = 720;
                std::vector<ComPtr<ID3D11Texture2D>> src, dst;
                std::vector<Image> serial;
                for (int k = 0; k <= kN; ++k) {
                    const Image p = Scene(kW, kH, k, 1);
                    src.push_back(Tex(*a, kW, kH, p.data()));
                    dst.push_back(Tex(*a, kW, kH, nullptr));
                }
                const RectI all{0, 0, int32_t(kW), int32_t(kH)};
                for (int pass = 0; pass < 2; ++pass) {
                    for (int k = 0; k <= kN; ++k) {
                        ComPtr<ID3D11RenderTargetView> rtv;
                        a->Device()->CreateRenderTargetView(dst[k].Get(), nullptr, &rtv);
                        FrameGenerator& g = pass ? *p2 : *p1;
                        if (!g.PushFrame(src[k].Get(), all, k + 1)) ++wrongInFlight;
                        if (k && !g.Interpolate(0.5f, rtv.Get())) ++wrongInFlight;
                        if (!pass && k) serial.push_back(Read(*a, dst[k].Get()));
                    }
                    if (pass)
                        for (int k = 1; k <= kN; ++k) wrongInFlight += Read(*a, dst[k].Get()) != serial[k - 1];
                }
            }
            // Acceleration() must not survive a push that failed before it reached the analysing GPU.
            for (const bool onMain : {false, true}) {
                auto g = CreateRemoteFrameGenerator(*a, *b, onMain, error);
                if (!g) return 3;
                FrameGenSettings hs;
                hs.flowScale = 0.7f;
                hs.hardwareAcceleration = true;
                g->SetSettings(hs);
                const Image px = Scene(640, 360, 0, 1);
                auto tex = Tex(*a, 640, 360, px.data());
                const RectI all{0, 0, 640, 360};
                wrongInFlight += g->Acceleration() != FrameGenAcceleration::None;
                g->PushFrame(tex.Get(), all, 1);
                g->PushFrame(tex.Get(), all, 2);
                const auto ran = g->Acceleration();
                wrongInFlight += ran != FrameGenAcceleration::None && ran != MatrixHardwareOf(B.vendor);
                if (A.vendor == Vendor::Nvidia && B.vendor == Vendor::Nvidia && ran == FrameGenAcceleration::None) printf("    no matrix hardware here\n");
                wrongInFlight += g->PushFrame(nullptr, all, 3) || g->Acceleration() != FrameGenAcceleration::None;
                g->PushFrame(tex.Get(), all, 4);
                g->Reset();
                wrongInFlight += g->Acceleration() != FrameGenAcceleration::None;
            }
            if (wrongInFlight) printf("    in flight: %d of 12 pairs wrong\n", wrongInFlight);
            const bool same = A.vendor == B.vendor;
            if (!splitOk || !p1Ok || !p2Ok) printf("    frames were not drawn on A\n");
            const bool ok = splitOk && p1Ok && p2Ok && wrongInFlight == 0 && bad == 0 && flags == 0 && stale == 0 && cutsSeen == 2 && cutsOk == 2 && images == expected && images >= 15 && (same ? (exactB == images || exactA == images) : worstMean < 0.1 && worst <= 24);
            printf("%s  A=%ls B=%ls: %d generated, identical to all-on-B %d, to all-on-A %d; closest: max %d, mean %.4f; real frames "
                   "wrong %d; return values that differ %d; stale %d; cuts %d/%d\n",
                   ok ? "PASS" : "FAIL", A.name.c_str(), B.name.c_str(), images, exactB, exactA, worst, worstMean, bad, flags, stale, cutsOk, cutsSeen);
            fflush(stdout);
            failures += !ok;
        }
    if (pairs == 0) {
        printf("SKIPPED: fewer than two adapters\n");
        return 77;
    }
    printf(failures ? "%d FAILED\n" : "ALL PASS\n", failures);
    return failures != 0;
}
