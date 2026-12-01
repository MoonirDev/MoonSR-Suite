// moonsr_matrix_refine_smoke: the matrix hardware refinement (src/framegen/matrix_refine.h) against the shaders, per adapter.
//   moonsr_matrix_refine_smoke [adapter name part] [--no-validation]
//
// Field and image comparison over both parent grids, 0 to 2 sub-pixel steps, overlay, scene cut, odd sizes and crops; what
// Acceleration() says at every point; toggling, resize, reset, destruction with work in flight; several generators at once;
// injected failures: each must end in the shaders without a hang. On adapters without support the output must be identical
// to hardwareAcceleration = false. Exit code: 0 pass, 1 fail, 3 hang, 77 no adapter has matrix hardware.
#include "core/log.h"
#include "framegen/frame_generator.h"
#include "framegen/matrix_refine.h"
#include "gpu/gpu_device.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

using namespace moonsr;
using Microsoft::WRL::ComPtr;
using Image = std::vector<uint32_t>;
using Hooks = MatrixRefineTestHooks;

namespace {

std::atomic<int64_t> gProgress{0};
int gFailures = 0;

void Expect(bool ok, const char* what) {
    gProgress = QpcNow();
    if (ok) return;
    ++gFailures;
    std::printf("    FAILED: %s\n", what);
    std::fflush(stdout);
}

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

// A pan with a disc that moves against it and a static overlay (bars and a block of text-like dots).
bool Overlay(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    return (x > w / 16 && x < w / 3 && y > h * 3 / 4 && y < h * 7 / 8) || (x > w * 2 / 3 && y > h / 12 && y < h / 5 && (x / 24 & 1));
}
Image Scene(uint32_t w, uint32_t h, int frame, uint32_t seed, bool overlay) {
    Image p(size_t(w) * h);
    const bool dark = seed == 9; // an unmistakable cut
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            const float dx = float(x) - w * 0.5f + 3.6f * frame, dy = float(y) - h * 0.4f;
            const bool disc = dx * dx + dy * dy < float(h * h) / 25.0f;
            const float n = disc ? Noise(float(x) + 3.6f * frame, float(y) - 0.9f * frame, seed + 3)
                                 : Noise(float(x) - 5.3f * frame, float(y) + 1.7f * frame, seed);
            uint32_t c = uint32_t(255.0f * std::clamp(n, 0.0f, 1.0f));
            if (dark) c = (255 - c) / 3;
            uint32_t v = c << 16 | (c * 7 / 8) << 8 | (255 - c);
            if (overlay && Overlay(x, y, w, h)) v = ((x / 6 + y / 6) & 1) ? 0xF0F0F0 : 0x202020;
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
    if (FAILED(g.Device()->CreateTexture2D(&d, data ? &s : nullptr, &t))) std::exit(2);
    return t;
}

// All subresources, tightly packed.
std::vector<uint8_t> ReadRaw(GpuDevice& g, ID3D11Texture2D* t, uint32_t bytes) {
    D3D11_TEXTURE2D_DESC d;
    t->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING;
    d.BindFlags = d.MiscFlags = 0;
    d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> s;
    if (FAILED(g.Device()->CreateTexture2D(&d, nullptr, &s))) std::exit(2);
    g.Context()->CopyResource(s.Get(), t);
    std::vector<uint8_t> out(size_t(d.Width) * d.Height * d.ArraySize * bytes);
    for (uint32_t a = 0; a < d.ArraySize; ++a) {
        D3D11_MAPPED_SUBRESOURCE m;
        if (FAILED(g.Context()->Map(s.Get(), a, D3D11_MAP_READ, 0, &m))) return {};
        for (uint32_t y = 0; y < d.Height; ++y)
            memcpy(&out[(size_t(a) * d.Height + y) * d.Width * bytes], static_cast<const char*>(m.pData) + size_t(y) * m.RowPitch, size_t(d.Width) * bytes);
        g.Context()->Unmap(s.Get(), a);
    }
    gProgress = QpcNow();
    return out;
}
Image Read(GpuDevice& g, ID3D11Texture2D* t) {
    const auto raw = ReadRaw(g, t, 4);
    Image p(raw.size() / 4);
    if (!raw.empty()) memcpy(p.data(), raw.data(), raw.size());
    return p;
}

struct Config {
    const char* name;
    FrameGenQuality quality;
    float flow;
    bool fast, precise;
    uint32_t w, h;
    RectI crop;
    bool overlay;
    // Limits: cells whose vector differs by more than 1/4 frame px (all, near the overlay), mean and largest image difference.
    double cells, near_, mean;
    int max;
};
FrameGenSettings Settings(const Config& c, bool hardware) {
    FrameGenSettings s;
    s.quality = c.quality;
    s.flowScale = c.flow;
    s.fastSearch = c.fast;
    s.preciseMotion = c.precise;
    s.hardwareAcceleration = hardware;
    return s;
}

// One generator fed with the synthetic scene.
class Rig {
public:
    Rig(GpuDevice& g, const Config& c, bool hardware) : g_(g), c_(c) {
        std::wstring error;
        fg_ = FrameGenerator::Create(g, error);
        if (!fg_) std::exit(2);
        fg_->SetSettings(Settings(c, hardware));
    }
    FrameGenerator& Fg() { return *fg_; }
    void Hardware(bool on) { fg_->SetSettings(Settings(c_, on)); }
    bool Push(int frame, uint32_t seed = 1) { return PushSize(frame, seed, c_.w, c_.h, c_.crop); }
    bool PushSize(int frame, uint32_t seed, uint32_t w, uint32_t h, RectI crop = {}) {
        const Image p = Scene(w, h, frame, seed, c_.overlay);
        auto t = Tex(g_, w, h, p.data());
        gProgress = QpcNow();
        return fg_->PushFrame(t.Get(), crop.Empty() ? RectI{0, 0, int32_t(w), int32_t(h)} : crop, frame + 1);
    }
    bool Shared() { // the one texture of the pass that is visible from outside
        const MotionFieldView v = fg_->MotionField();
        ComPtr<ID3D11Resource> r;
        ComPtr<ID3D11Texture2D> t;
        if (!v.valid || !v.staticMask) return false;
        v.staticMask->GetResource(&r);
        if (FAILED(r.As(&t))) return false;
        D3D11_TEXTURE2D_DESC d;
        t->GetDesc(&d);
        return d.MiscFlags != 0;
    }
    ComPtr<ID3D11Texture2D> Draw(float t = 0.5f) { // without reading back
        const Size s = fg_->FrameSize();
        auto out = Tex(g_, std::max(1u, s.width), std::max(1u, s.height), nullptr);
        ComPtr<ID3D11RenderTargetView> rtv;
        if (FAILED(g_.Device()->CreateRenderTargetView(out.Get(), nullptr, &rtv))) std::exit(2);
        return fg_->Interpolate(t, rtv.Get()) ? out : nullptr;
    }
    Image Interp(float t = 0.5f) {
        auto out = Draw(t);
        return out ? Read(g_, out.Get()) : Image{};
    }
    Image Real(uint32_t i) { return Read(g_, fg_->RealFrame(i)); }
    std::vector<float> Field(MotionFieldView& view) {
        view = fg_->MotionField();
        if (!view.valid) return {};
        ComPtr<ID3D11Resource> r;
        view.flow->GetResource(&r);
        ComPtr<ID3D11Texture2D> t;
        if (FAILED(r.As(&t))) return {};
        const auto raw = ReadRaw(g_, t.Get(), 16);
        std::vector<float> f(raw.size() / 4);
        if (!raw.empty()) memcpy(f.data(), raw.data(), raw.size());
        return f;
    }
    GpuDevice& Gpu() { return g_; }

private:
    GpuDevice& g_;
    Config c_;
    std::unique_ptr<FrameGenerator> fg_;
};

void Diff(const Image& a, const Image& b, int& mx, double& mean) {
    mx = a.size() == b.size() && !a.empty() ? 0 : 999;
    mean = mx ? 999 : 0;
    if (mx) return;
    for (size_t i = 0; i < a.size(); ++i)
        for (int k = 0; k < 24; k += 8) {
            const int d = std::abs(int(a[i] >> k & 255) - int(b[i] >> k & 255));
            mx = std::max(mx, d);
            mean += d;
        }
    mean /= double(a.size() * 3);
}

const RectI kFull{};
constexpr auto kPerf = FrameGenQuality::Performance;
const Config kFast{"fast 70%, 1 step", kPerf, 0.7f, true, false, 640, 360, kFull, true, 0.002, 0.006, 0.008, 60};
const Config kConfigs[] = {
    // 16x16 parent blocks: the shader is the same method, so the limits are tight.
    kFast,
    {"fast 70%, 1 step, no overlay", kPerf, 0.7f, true, false, 640, 360, kFull, false, 0.002, 1, 0.008, 60},
    {"fast 70%, 2 steps", kPerf, 0.7f, true, true, 640, 360, kFull, true, 0.002, 0.006, 0.008, 60},
    {"fast 100%, 2 steps", kPerf, 1.0f, true, true, 640, 360, kFull, true, 0.002, 0.006, 0.008, 60},
    {"fast 83%, odd size", kPerf, 0.83f, true, false, 801, 449, kFull, true, 0.002, 0.006, 0.008, 60},
    {"fast 70%, odd crop", kPerf, 0.7f, true, false, 700, 400, RectI{33, 17, 33 + 501, 17 + 303}, true, 0.002, 0.006, 0.008, 60},
    {"fast 70%, 1280x720", kPerf, 0.7f, true, false, 1280, 720, kFull, true, 0.002, 0.006, 0.008, 60},
    // 8x8 parent blocks. Without sub-pixel steps the methods are the same again.
    {"50%, 4 candidates, 0 steps", kPerf, 0.5f, true, false, 640, 360, kFull, true, 0.002, 0.006, 0.008, 60},
    {"50%, 4 candidates, 0 steps, odd size", kPerf, 0.5f, false, false, 803, 451, kFull, true, 0.002, 0.006, 0.008, 60},
    {"25%, 4 candidates, 0 steps", kPerf, 0.25f, true, false, 640, 360, kFull, true, 0.002, 0.006, 0.008, 60},
    {"70% local search, 0 steps", kPerf, 0.7f, false, false, 640, 360, kFull, true, 0.002, 0.006, 0.008, 60},
    // The sub-pixel steps of the shader differ here (SubPixel instead of Lucas-Kanade).
    {"50%, 4 candidates, 1 step", kPerf, 0.5f, true, true, 640, 360, kFull, true, 0.45, 0.35, 0.15, 90},
    {"Balanced 50%, 4 candidates, 1 step", FrameGenQuality::Balanced, 0.5f, false, false, 640, 360, kFull, true, 0.45, 0.35, 0.15, 90},
    {"Quality 70%, 9 candidates, 2 steps", FrameGenQuality::Quality, 0.7f, false, false, 640, 360, kFull, true, 0.45, 0.35, 0.15, 90},
};

// One pair on the matrix hardware after `frame` - 1 pairs on the shaders, against the same pair on the shaders: the histories
// are identical, so nothing accumulates. `whole`: all pairs on the matrix hardware instead (reported, loosely limited).
struct Difference {
    double cells = 0, near_ = 0, vector = 0, mean = 0;
    int max = 0;
    void Worst(const Difference& d) {
        cells = std::max(cells, d.cells);
        near_ = std::max(near_, d.near_);
        vector = std::max(vector, d.vector);
        mean = std::max(mean, d.mean);
        max = std::max(max, d.max);
    }
};
Difference ComparePair(Rig& sh, Rig& hw) {
    Difference out;
    MotionFieldView va, vb;
    const auto a = sh.Field(va), b = hw.Field(vb);
    const bool same = !a.empty() && a.size() == b.size() && va.cells == vb.cells;
    Expect(same, "field size");
    if (!same) return out;
    const Size frame = hw.Fg().FrameSize();
    size_t bad = 0, near_ = 0, nearBad = 0;
    double sum = 0;
    for (size_t i = 0; i < a.size() / 4; ++i) {
        const double d = std::hypot(double(a[i * 4] - b[i * 4]), double(a[i * 4 + 1] - b[i * 4 + 1]));
        sum += std::isfinite(d) ? d : 1e6;
        const bool differs = !(d <= 0.25);
        bad += differs;
        const size_t k = i % (size_t(va.cells.width) * va.cells.height);
        const int x = int((double(k % va.cells.width) + 0.5) * va.cellSizePx), y = int((double(k / va.cells.width) + 0.5) * va.cellSizePx);
        bool close = false;
        for (int oy = -12; oy <= 12 && !close; oy += 6)
            for (int ox = -12; ox <= 12 && !close; ox += 6)
                close = Overlay(uint32_t(std::clamp(x + ox, 0, int(frame.width) - 1)), uint32_t(std::clamp(y + oy, 0, int(frame.height) - 1)), frame.width, frame.height);
        near_ += close;
        nearBad += close && differs;
    }
    out.cells = double(bad) / double(a.size() / 4);
    out.near_ = double(nearBad) / double(std::max<size_t>(near_, 1));
    out.vector = sum / double(a.size() / 4);
    Diff(sh.Interp(), hw.Interp(), out.max, out.mean);
    return out;
}

void Compare(GpuDevice& g, const Config& c, FrameGenAcceleration kind, const char* suffix = "") {
    Difference one, all;
    for (int pair : {1, 3, 5}) {
        Rig sh(g, c, false), hw(g, c, false);
        for (int f = 0; f < pair; ++f) {
            Expect(sh.Push(f) && hw.Push(f), "PushFrame");
            sh.Interp(), hw.Interp();
        }
        hw.Hardware(true);
        const uint64_t runs0 = MatrixRefineHooks().runs;
        Expect(sh.Push(pair) && hw.Push(pair), "PushFrame");
        Expect(hw.Fg().PairInfo().valid, "a pair was skipped");
        Expect(hw.Fg().Acceleration() == kind && sh.Fg().Acceleration() == FrameGenAcceleration::None, "Acceleration of a pair");
        Expect(MatrixRefineHooks().runs - runs0 == 1, "runs on the matrix hardware");
        one.Worst(ComparePair(sh, hw));
    }
    Rig sh(g, c, false), hw(g, c, true);
    for (int f = 0; f < 6; ++f) {
        Expect(sh.Push(f) && hw.Push(f), "PushFrame");
        if (f) Expect(hw.Fg().Acceleration() == kind, "Acceleration of a pair");
        if (f) all.Worst(ComparePair(sh, hw));
    }
    const bool ok = one.cells <= c.cells && one.near_ <= c.near_ && one.mean <= c.mean && one.max <= c.max && all.mean <= 3 * c.mean;
    std::printf("  %-4s %-44s cells %.3f%% (near the overlay %.3f%%) vector %.4f px image mean %.4f max %d | all pairs: cells %.3f%% vector "
                "%.4f px image mean %.4f max %d\n", ok ? "ok" : "BAD", (std::string(c.name) + suffix).c_str(), one.cells * 100, one.near_ * 100,
                one.vector, one.mean, one.max, all.cells * 100, all.vector, all.mean, all.max);
    Expect(ok, "difference between shader and matrix hardware");
}

// Shaders only, from a fresh generator: the reference for "identical to hardwareAcceleration = false".
std::vector<Image> Reference(GpuDevice& g, const Config& c, int pairs) {
    Rig r(g, c, false);
    std::vector<Image> out;
    for (int f = 0; f <= pairs; ++f) {
        r.Push(f);
        if (f) out.push_back(r.Interp());
    }
    return out;
}
void ExpectIdentical(Rig& r, const std::vector<Image>& ref, const char* what) { // after Reset or on a fresh generator
    bool same = true;
    for (int f = 0; f <= int(ref.size()); ++f) {
        same = r.Push(f) && same;
        if (f) same = r.Interp() == ref[size_t(f) - 1] && same;
    }
    Expect(same, what);
}

void TruthTable(GpuDevice& g, FrameGenAcceleration kind) {
    constexpr auto kNone = FrameGenAcceleration::None;
    const auto ref = Reference(g, kFast, 3);
    Rig r(g, kFast, true);
    FrameGenerator& fg = r.Fg();
    const auto is = [&](FrameGenAcceleration a, const char* what) { Expect(fg.Acceleration() == a, what); };
    is(kNone, "Acceleration before any frame");
    r.Push(0);
    is(kNone, "Acceleration after one frame");
    r.Push(1);
    is(kind, "Acceleration after the first pair");
    fg.Reset();
    is(kNone, "Acceleration after Reset");
    r.Push(2);
    is(kNone, "Acceleration after Reset and one frame");
    r.Push(3);
    is(kind, "Acceleration after Reset and a pair");
    r.Hardware(false);
    is(kNone, "Acceleration right after turning it off");
    r.Push(4);
    is(kNone, "Acceleration of a pair with it off");
    Expect(!r.Shared(), "ordinary textures while it is off");
    Expect(fg.PairInfo().valid && !r.Interp().empty(), "turning it off skipped a pair");
    r.Hardware(true);
    is(kNone, "Acceleration right after turning it on");
    r.Push(5);
    is(kind, "Acceleration of the next pair");
    Expect(r.Shared(), "shared textures while it is on");
    Expect(fg.PairInfo().valid && !r.Interp().empty(), "turning it on skipped a pair");
    Expect(!fg.PushFrame(nullptr, RectI{0, 0, 8, 8}, 1), "PushFrame(null)");
    is(kNone, "Acceleration after a failed push");
    r.PushSize(6, 1, 500, 281);
    is(kNone, "Acceleration after a resize");
    r.PushSize(7, 1, 500, 281);
    is(kind, "Acceleration of the first pair after a resize");
    r.PushSize(8, 1, 500, 281, RectI{0, 0, 400, 225});
    is(kNone, "Acceleration after another crop");
    r.PushSize(9, 1, 500, 281, RectI{0, 0, 400, 225});
    is(kind, "Acceleration of the pair after another crop");
    FrameGenSettings s = Settings(kFast, true);
    s.flowScale = 0.5f;
    fg.SetSettings(s);
    r.Push(10), r.Push(11);
    is(kind, "Acceleration with the other parent grid");
    s.flowScale = 0.6f; // another grid and off at the same time
    s.hardwareAcceleration = false;
    fg.SetSettings(s);
    r.Push(12), r.Push(13);
    Expect(!r.Shared() && fg.PairInfo().valid, "ordinary textures after a change of grid with it off");
    s.hardwareAcceleration = true;
    s.hudProtection = false;
    fg.SetSettings(s);
    r.Push(12), r.Push(13);
    is(kind, "Acceleration without HUD protection");
    r.Hardware(false);
    fg.Reset();
    ExpectIdentical(r, ref, "off after on: identical to never on");
    r.Hardware(true);
    fg.Reset();
    r.Push(0), r.Push(1);
    is(kind, "Acceleration after off, Reset and on");
    // Cut: no blend across it.
    r.Push(2, 9);
    is(kind, "Acceleration of a cut pair");
    Expect(r.Interp(0.25f) == r.Real(1) && r.Interp(0.75f) == r.Real(0), "scene cut shows a real frame");
    for (int f = 0; f < 12; ++f) { // toggling at every pair
        r.Hardware((f & 1) != 0);
        Expect(r.Push(3 + f, 9), "push while toggling");
        is((f & 1) ? kind : kNone, "Acceleration while toggling");
        int m;
        double e;
        const Image img = r.Interp();
        Diff(img, r.Real(0), m, e);
        Expect(!img.empty() && m != 0 && e < 60, "image while toggling");
    }
    // Interpolate after a switch, before the next push.
    r.Hardware(true);
    Expect(!r.Interp().empty(), "interpolate right after a switch");
    std::printf("  truth table done\n");
}

// Pairs queued without reading anything back give the same images as one at a time.
void InFlight(GpuDevice& g) {
    constexpr int kN = 24;
    Config c = kFast;
    c.w = 1280;
    c.h = 720;
    std::vector<Image> serial;
    std::vector<ComPtr<ID3D11Texture2D>> late;
    Rig a(g, c, true), b(g, c, true);
    std::vector<ComPtr<ID3D11Texture2D>> src;
    for (int f = 0; f <= kN; ++f) {
        const Image p = Scene(c.w, c.h, f, 1, true);
        src.push_back(Tex(g, c.w, c.h, p.data()));
        gProgress = QpcNow();
    }
    const RectI all{0, 0, int32_t(c.w), int32_t(c.h)};
    for (int f = 0; f <= kN; ++f) {
        Expect(a.Fg().PushFrame(src[f].Get(), all, f), "push");
        if (f) serial.push_back(a.Interp());
    }
    for (int f = 0; f <= kN; ++f) {
        Expect(b.Fg().PushFrame(src[f].Get(), all, f), "push in flight");
        if (f) late.push_back(b.Draw());
    }
    int wrong = 0;
    for (int i = 0; i < kN; ++i) wrong += !late[i] || Read(g, late[i].Get()) != serial[i];
    Expect(wrong == 0, "pairs in flight differ from pairs one at a time");
    // Destruction with work in flight, also in the middle of a resize.
    for (int k = 0; k < 4; ++k) {
        Rig r(g, c, true);
        for (int f = 0; f < 6; ++f) {
            r.Fg().PushFrame(src[f].Get(), k & 1 ? RectI{0, 0, 640 + 8 * (f / 2), 360} : all, f);
            if (f & 1) r.Draw();
        }
        g.Context()->Flush();
    }
    Expect(!Read(g, src[0].Get()).empty() && g.DeviceStatus() == S_OK, "device after destruction in flight");
    std::printf("  in flight: %d of %d pairs wrong\n", wrong, kN);
}

void Faults(GpuDevice& g, FrameGenAcceleration kind) {
    Hooks& hooks = MatrixRefineHooks();
    const auto ref = Reference(g, kFast, 3);
    for (int fault = Hooks::Create; fault <= Hooks::NeverStart; ++fault) {
        static const char* names[] = {"", "creation", "attach", "D3D11 signal", "submit", "fence never signalled", "work never starts"};
        const bool setup = fault == Hooks::Create || fault == Hooks::Attach;
        for (int mode = 0; mode < 5; ++mode) {
            // 0: read back at once (the CPU waits for the GPU) 1: many pairs first 2: destroy at once 3: resize at once 4: option off at once
            const int64_t t0 = QpcNow();
            Rig r(g, kFast, true);
            if (setup) hooks.fault = fault;
            r.Push(0);
            r.Push(1);
            Expect(r.Fg().Acceleration() == (setup ? FrameGenAcceleration::None : kind), "Acceleration before the fault");
            hooks.fault = fault;
            Expect(r.Push(2), "push with a fault");
            Expect(r.Fg().PairInfo().valid, "a fault skipped the pair");
            if (mode == 1)
                for (int f = 3; f < 24; ++f) Expect(r.Push(f), "pushes with a fault");
            if (mode == 2) {
                hooks.fault = Hooks::None;
            } else if (mode == 4) {
                r.Hardware(false);
                Expect(r.Push(3), "push after switching off with a fault");
                hooks.fault = Hooks::None;
                Expect(!r.Interp().empty(), "image after switching off with a fault");
            } else if (mode == 3) {
                Expect(r.PushSize(3, 1, 500, 281) && r.PushSize(4, 1, 500, 281), "resize with a fault");
                hooks.fault = Hooks::None;
                Expect(!r.Interp().empty(), "image after a resize with a fault");
            } else {
                int m;
                double e;
                const Image img = r.Interp();
                Diff(img, r.Real(0), m, e);
                Expect(!img.empty(), "image with a fault");
                Expect(r.Fg().Acceleration() == FrameGenAcceleration::None, "Acceleration after a fault");
                hooks.fault = Hooks::None;
                Expect(r.Push(30) && r.Push(31), "pushes after a fault");
                Expect(r.Fg().Acceleration() == FrameGenAcceleration::None, "the fallback must be permanent");
                r.Fg().Reset();
                ExpectIdentical(r, ref, "after a fault: identical to the shaders");
                if (fault == Hooks::Signal || fault == Hooks::Submit) // the shader ran for the failed pair itself
                    Expect(e < 40, "image of the failed pair");
            }
            hooks.fault = Hooks::None;
            const double ms = QpcToMs(QpcNow() - t0);
            Expect(ms < 8000, "time to recover");
            if (mode == 0) std::printf("  fault '%s': recovered, %.0f ms in all\n", names[fault], ms);
        }
        Expect(g.DeviceStatus() == S_OK, "device after faults");
        std::fflush(stdout);
    }
    // A fresh generator works again, and the old waits are gone from the queue.
    Rig r(g, kFast, true);
    r.Push(0), r.Push(1);
    Expect(r.Fg().Acceleration() == kind && !r.Interp().empty(), "a new generator after the faults");
}

void Unsupported(GpuDevice& g) {
    for (const Config& c : {kFast, kConfigs[7]}) {
        const auto ref = Reference(g, c, 4);
        Rig r(g, c, true);
        ExpectIdentical(r, ref, "unsupported adapter: identical to hardwareAcceleration = false");
        Expect(r.Fg().Acceleration() == FrameGenAcceleration::None, "unsupported adapter: None");
    }
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    InitLog(L"matrix_refine_smoke.log");
    Hooks& hooks = MatrixRefineHooks();
    hooks.validation = true;
    std::wstring want;
    for (int i = 1; i < argc; ++i) {
        if (std::wstring(argv[i]) == L"--no-validation") hooks.validation = false;
        else want = argv[i];
    }
    gProgress = QpcNow();
    std::thread([] { // a hang is a failure, not a stuck test
        for (;;) {
            Sleep(500);
            if (QpcToMs(QpcNow() - gProgress) > 30000) {
                std::printf("HANG\n");
                ExitProcess(3);
            }
        }
    }).detach();

    struct Gpu {
        AdapterInfo info;
        std::unique_ptr<GpuDevice> device;
    };
    std::vector<Gpu> supported;
    for (const AdapterInfo& a : GpuDevice::EnumerateAdapters()) {
        if (a.isSoftware || (!want.empty() && a.name.find(want) == std::wstring::npos)) continue;
        std::wstring error, why;
        auto g = GpuDevice::Create(&a.luid, error);
        if (!g) {
            std::printf("%ls: no device\n", a.name.c_str());
            ++gFailures;
            continue;
        }
        const bool ok = MatrixRefine::Create(*g, why) != nullptr;
        std::printf("== %ls: %s\n", a.name.c_str(), ok ? "matrix hardware" : "no matrix hardware");
        if (!ok) {
            std::printf("  %ls\n", why.c_str());
            Unsupported(*g);
            continue;
        }
        const FrameGenAcceleration kind = MatrixHardwareOf(a.vendor);
        for (const Config& c : kConfigs) Compare(*g, c, kind);
        hooks.forceHalfResult = true;
        for (int i : {0, 2, 7}) Compare(*g, kConfigs[i], kind, " [16-bit result]");
        hooks.forceHalfResult = false;
        for (int dims : {1608, 816, 808}) { // M, N; not every device has every size
            hooks.forceDims = dims;
            if (MatrixRefine::Create(*g, why))
                for (int i : {0, 2, 7, 13}) Compare(*g, kConfigs[i], kind, dims == 1608 ? " [16x16x8]" : dims == 816 ? " [8x16x16]" : " [8x16x8]");
            else
                std::printf("  matrix size %dx16x%d: not offered\n", dims / 100, dims % 100);
        }
        hooks.forceDims = 0;
        TruthTable(*g, kind);
        InFlight(*g);
        Faults(*g, kind);
        Expect(hooks.instances == 0, "instances left over");
        supported.push_back({a, std::move(g)});
    }
    // Several generators at once, on every supported GPU and twice on the first.
    if (!supported.empty()) {
        std::vector<std::unique_ptr<Rig>> rigs;
        for (auto& s : supported) rigs.push_back(std::make_unique<Rig>(*s.device, kFast, true));
        rigs.push_back(std::make_unique<Rig>(*supported[0].device, kFast, true));
        std::vector<std::vector<Image>> out(rigs.size());
        for (int f = 0; f < 5; ++f)
            for (size_t i = 0; i < rigs.size(); ++i) {
                rigs[i]->Push(f);
                if (f) Expect(rigs[i]->Fg().Acceleration() != FrameGenAcceleration::None, "Acceleration with several generators");
                if (f) out[i].push_back(rigs[i]->Interp());
            }
        Expect(out.front() == out.back(), "two generators on one GPU differ");
        for (size_t i = 0; i < supported.size(); ++i) {
            Rig alone(*supported[i].device, kFast, true);
            std::vector<Image> ref;
            for (int f = 0; f < 5; ++f) {
                alone.Push(f);
                if (f) ref.push_back(alone.Interp());
            }
            Expect(ref == out[i], "a generator among several differs from one alone");
        }
        std::printf("%zu generators at once\n", rigs.size());
    }
    Expect(hooks.instances == 0, "instances left over at the end");
    Expect(hooks.messages == 0, "validation messages");
    std::printf("Vulkan validation %s: %d messages\n", hooks.validation ? "on" : "off", hooks.messages.load());
    std::fflush(stdout);
    if (gFailures) {
        std::printf("%d FAILED\n", gFailures);
        return 1;
    }
    if (supported.empty()) {
        std::printf("SKIPPED: no adapter has matrix hardware\n");
        return 77;
    }
    std::printf("ALL PASS\n");
    return 0;
}
