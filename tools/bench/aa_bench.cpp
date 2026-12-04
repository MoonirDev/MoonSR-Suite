// moonsr_bench --aa: anti-aliasing measurement, milestone M1 of documentation/research/anti_aliasing.md.
// Owner: upscaling-engineer (algorithms) with shader-engineer (HLSL under shaders/aa/).
//
// Synthetic scenes with a known structure are generated on the CPU as hard, aliased 8-bit pictures (what a game without
// anti-aliasing produces and what MoonSR captures), the real AaPass runs on the GPU, and the following are measured on
// the read-back output:
//   - edge-step reduction: the mean over scanlines of the largest luma step in that scanline (and the same over
//     columns), on hard edges at 20, 30, 45, 60 and 70 degrees. An aliased edge has one large step per row; the filter
//     spreads it over two pixels, so the largest step must shrink;
//   - exact edges: the same measure on 0 and 90 degree edges, which the pixel grid already resolves exactly. The
//     filter must leave them (nearly) alone: blurring them is softening, not anti-aliasing;
//   - texture preservation: luma standard deviation and RMS of the 4-neighbour Laplacian on a 4 px checker with noise,
//     after / before. Both must stay close to 1: high-frequency texture must not be blurred. The 2 px checker is
//     printed but not judged (every pixel of it is a staircase corner);
//   - thin-line contrast: mean luma of one-pixel lines after / before (text and one-pixel strokes must stay sharp);
//   - HUD protection: changed pixels and maximum change inside the known text mask over a busy background; the
//     thin-stroke guard must leave >= 99 % of the stroke pixels untouched;
//   - gradient: maximum change on a smooth gradient (nothing to anti-alias there);
//   - AaStats after the run: hard-edge density, effective strength, reason; GPU time (timestamp median).
// These are measurements of this filter, not a comparison with in-game anti-aliasing.
#include "aa_bench.h"

#include "imageops.h"
#include "metrics.h"

#include "aa/aa_pass.h"
#include "framegen/motion_estimator.h"
#include "gpu/gpu_device.h"

#include <windows.h>
#include <d3d11_1.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>
#include <string>

namespace bench {
namespace {

using Microsoft::WRL::ComPtr;
using namespace moonsr;
namespace fs = std::filesystem;

constexpr float kPi = 3.14159265358979f;

float Lum8(uint8_t b, uint8_t g, uint8_t r) { return 0.114f * b + 0.587f * g + 0.299f * r; }
float LumaAt(const Image& im, int x, int y) {
    const uint8_t* p = im.Row(static_cast<uint32_t>(y)) + static_cast<size_t>(x) * 4;
    return Lum8(p[0], p[1], p[2]);
}
void SetPx(Image& im, int x, int y, uint8_t b, uint8_t g, uint8_t r) {
    uint8_t* p = im.Row(static_cast<uint32_t>(y)) + static_cast<size_t>(x) * 4;
    p[0] = b; p[1] = g; p[2] = r; p[3] = 255;
}

enum class Kind { Edge, Exact, Lines, Texture, TextureInfo, Hud, Gradient };

struct Scene {
    std::string name;
    Kind kind = Kind::Edge;
    Image img;
    std::vector<uint8_t> hud; // 1 = HUD / text stroke pixel
};

void GenEdge(int W, int H, float degrees, Image& im) {
    im.Alloc(W, H);
    const float a = degrees * kPi / 180.0f;
    const float nx = std::cos(a), ny = std::sin(a);
    const float cx = W * 0.5f, cy = H * 0.5f;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const float d = (x + 0.5f - cx) * nx + (y + 0.5f - cy) * ny;
            const uint8_t v = d < 0.0f ? 218 : 34;
            SetPx(im, x, y, v, v, v);
        }
}

void GenLines(int W, int H, Image& im) {
    im.Alloc(W, H);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const bool on = (x % 8 == 0) || (y % 8 == 0);
            const uint8_t v = on ? 225 : 28;
            SetPx(im, x, y, v, v, v);
        }
}

void GenTexture(int W, int H, int block, Image& im) {
    im.Alloc(W, H);
    uint32_t seed = 0x12345678u;
    auto rnd = [&seed] {
        seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
        return static_cast<float>(seed & 0xFFFF) / 65535.0f;
    };
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const bool c = (((x / block) + (y / block)) & 1) != 0;
            const float n = (rnd() - 0.5f) * 34.0f;
            const float v = std::clamp((c ? 196.0f : 54.0f) + n, 0.0f, 255.0f);
            const uint8_t b = static_cast<uint8_t>(v);
            SetPx(im, x, y, b, b, b);
        }
}

// Busy background plus one-pixel white strokes that look like small text; the mask marks exactly the stroke pixels.
void GenTextHud(int W, int H, Scene& s) {
    Image& im = s.img;
    im.Alloc(W, H);
    s.hud.assign(static_cast<size_t>(W) * H, 0);
    uint32_t seed = 0x9e3779b9u;
    auto rnd = [&seed] {
        seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
        return static_cast<float>(seed & 0xFFFF) / 65535.0f;
    };
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const bool c = (((x / 2) + (y / 2)) & 1) != 0;
            const float n = (rnd() - 0.5f) * 26.0f;
            const float v = std::clamp((c ? 150.0f : 70.0f) + n, 0.0f, 255.0f);
            const uint8_t b = static_cast<uint8_t>(v);
            SetPx(im, x, y, b, b, b);
        }
    // Three rows of 12 one-pixel glyph strokes; each glyph is a vertical stem with two horizontal arms.
    for (int row = 0; row < 3; ++row) {
        const int y0 = 80 + row * 46;
        for (int g = 0; g < 12; ++g) {
            const int x0 = 70 + g * 90;
            for (int k = 0; k < 9; ++k) {
                const int y = y0 + k;
                if (y >= 0 && y < H && x0 >= 0 && x0 < W) {
                    SetPx(im, x0, y, 245, 245, 245);
                    s.hud[static_cast<size_t>(y) * W + x0] = 1;
                }
            }
            for (int k = 1; k <= 5; ++k) {
                const int x = x0 + k;
                if (x >= 0 && x < W) {
                    SetPx(im, x, y0, 245, 245, 245);
                    s.hud[static_cast<size_t>(y0) * W + x] = 1;
                    SetPx(im, x, y0 + 8, 245, 245, 245);
                    s.hud[static_cast<size_t>(y0 + 8) * W + x] = 1;
                }
            }
        }
    }
}

void GenGradient(int W, int H, Image& im) {
    im.Alloc(W, H);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const float u = static_cast<float>(x) / std::max(1, W - 1);
            const float v = static_cast<float>(y) / std::max(1, H - 1);
            const float t = 0.5f * u + 0.5f * v;
            const float val = 24.0f + 208.0f * (t * t * (3.0f - 2.0f * t));
            const uint8_t b = static_cast<uint8_t>(std::clamp(val, 0.0f, 255.0f));
            SetPx(im, x, y, b, b, b);
        }
}

// Mean over scanlines of the largest horizontal luma step, averaged with the same measure over columns. An aliased
// edge puts the whole transition into one pixel pair; a resolved edge spreads it over two pairs and the largest step
// halves. Independent of how many edge pixels there are, so it is not diluted by large flat areas.
double MeanMaxStep(const Image& im) {
    double sumX = 0.0, sumY = 0.0;
    for (uint32_t y = 1; y + 1 < im.h; ++y) {
        float m = 0.0f;
        for (uint32_t x = 1; x + 2 < im.w; ++x)
            m = std::max(m, std::abs(LumaAt(im, static_cast<int>(x) + 1, static_cast<int>(y)) -
                                     LumaAt(im, static_cast<int>(x), static_cast<int>(y))));
        sumX += m;
    }
    for (uint32_t x = 1; x + 1 < im.w; ++x) {
        float m = 0.0f;
        for (uint32_t y = 1; y + 2 < im.h; ++y)
            m = std::max(m, std::abs(LumaAt(im, static_cast<int>(x), static_cast<int>(y) + 1) -
                                     LumaAt(im, static_cast<int>(x), static_cast<int>(y))));
        sumY += m;
    }
    return 0.5 * (sumX / static_cast<double>(im.h - 2) + sumY / static_cast<double>(im.w - 2));
}

// RMS of the 4-neighbour Laplacian on luma, 0..255 units.
double HighPassEnergy(const Image& im) {
    double sum = 0.0;
    size_t n = 0;
    for (uint32_t y = 1; y + 1 < im.h; ++y)
        for (uint32_t x = 1; x + 1 < im.w; ++x) {
            const float c = LumaAt(im, static_cast<int>(x), static_cast<int>(y));
            const float lap = 4.0f * c - LumaAt(im, static_cast<int>(x) + 1, static_cast<int>(y)) -
                              LumaAt(im, static_cast<int>(x) - 1, static_cast<int>(y)) -
                              LumaAt(im, static_cast<int>(x), static_cast<int>(y) + 1) -
                              LumaAt(im, static_cast<int>(x), static_cast<int>(y) - 1);
            sum += static_cast<double>(lap) * lap;
            ++n;
        }
    return n ? std::sqrt(sum / static_cast<double>(n)) : 0.0;
}

// Standard deviation of luma over the whole picture: the fair way to ask "did the texture keep its contrast". The
// Laplacian energy is dominated by corner pixels, which a corner-resolving filter changes by design.
double LumaStdDev(const Image& im) {
    double sum = 0.0, sum2 = 0.0;
    size_t n = 0;
    for (uint32_t y = 0; y < im.h; ++y)
        for (uint32_t x = 0; x < im.w; ++x) {
            const double v = LumaAt(im, static_cast<int>(x), static_cast<int>(y));
            sum += v;
            sum2 += v * v;
            ++n;
        }
    if (!n) return 0.0;
    const double mean = sum / static_cast<double>(n);
    const double var = sum2 / static_cast<double>(n) - mean * mean;
    return var > 0.0 ? std::sqrt(var) : 0.0;
}

double MeanLuma(const Image& im, const std::vector<uint8_t>& mask) {
    double sum = 0.0;
    size_t n = 0;
    for (uint32_t y = 0; y < im.h; ++y)
        for (uint32_t x = 0; x < im.w; ++x) {
            if (!mask[static_cast<size_t>(y) * im.w + x]) continue;
            sum += LumaAt(im, static_cast<int>(x), static_cast<int>(y));
            ++n;
        }
    return n ? sum / static_cast<double>(n) : 0.0;
}

struct HudResult {
    size_t changed = 0, total = 0;
    int maxDiff = 0;
};

HudResult HudDifference(const Image& a, const Image& b, const std::vector<uint8_t>& mask) {
    HudResult r;
    for (uint32_t y = 0; y < a.h; ++y)
        for (uint32_t x = 0; x < a.w; ++x) {
            if (!mask[static_cast<size_t>(y) * a.w + x]) continue;
            ++r.total;
            const uint8_t* pa = a.Row(y) + static_cast<size_t>(x) * 4;
            const uint8_t* pb = b.Row(y) + static_cast<size_t>(x) * 4;
            int d = 0;
            for (int c = 0; c < 3; ++c) d = std::max(d, std::abs(static_cast<int>(pa[c]) - static_cast<int>(pb[c])));
            r.maxDiff = std::max(r.maxDiff, d);
            if (d > 0) ++r.changed;
        }
    return r;
}

struct MaskChange {
    double meanAbs = 0.0;
    double changedPct = 0.0;
    int maxDiff = 0;
    size_t total = 0;
};

MaskChange MaskPixelChange(const Image& a, const Image& b, const std::vector<uint8_t>& mask) {
    MaskChange r;
    double sum = 0.0;
    size_t changed = 0;
    for (uint32_t y = 0; y < a.h; ++y)
        for (uint32_t x = 0; x < a.w; ++x) {
            if (!mask[static_cast<size_t>(y) * a.w + x]) continue;
            ++r.total;
            const size_t i = (static_cast<size_t>(y) * a.w + x) * 4;
            int d = 0;
            for (int c = 0; c < 3; ++c)
                d = std::max(d, std::abs(static_cast<int>(a.px[i + c]) - static_cast<int>(b.px[i + c])));
            if (d) ++changed;
            r.maxDiff = std::max(r.maxDiff, d);
            sum += static_cast<double>(d);
        }
    r.meanAbs = r.total ? sum / static_cast<double>(r.total) : 0.0;
    r.changedPct = r.total ? 100.0 * static_cast<double>(changed) / static_cast<double>(r.total) : 0.0;
    return r;
}

int MaxDifference(const Image& a, const Image& b) {
    int d = 0;
    for (size_t i = 0; i < a.px.size(); i += 4)
        for (int c = 0; c < 3; ++c) d = std::max(d, std::abs(static_cast<int>(a.px[i + c]) - static_cast<int>(b.px[i + c])));
    return d;
}

// How much of the picture the filter touched: share of pixels with any channel change, mean and maximum change per pixel
// (0..255). On a real frame this is the honest "did it do anything" number; the energy ratio says whether the finest
// detail survived.
struct PixelChangeStats {
    double changedPct = 0.0;
    double meanAbs = 0.0;
    int maxDiff = 0;
};

PixelChangeStats PixelChange(const Image& a, const Image& b, uint32_t border = 0, int tolerance = 0) {
    PixelChangeStats s;
    size_t changed = 0, n = 0;
    double sum = 0.0;
    for (uint32_t y = border; y + border < a.h; ++y) {
        for (uint32_t x = border; x + border < a.w; ++x) {
            const size_t i = (static_cast<size_t>(y) * a.w + x) * 4;
            int d = 0;
            for (int c = 0; c < 3; ++c)
                d = std::max(d, std::abs(static_cast<int>(a.px[i + c]) - static_cast<int>(b.px[i + c])));
            if (d > tolerance) ++changed;
            s.maxDiff = std::max(s.maxDiff, d);
            sum += static_cast<double>(d);
            ++n;
        }
    }
    s.changedPct = n ? 100.0 * static_cast<double>(changed) / static_cast<double>(n) : 0.0;
    s.meanAbs = n ? sum / static_cast<double>(n) : 0.0;
    return s;
}

// ------------------------------------------------------------------ GPU harness
struct Harness {
    GpuDevice* dev = nullptr;
    std::unique_ptr<AaPass> pass;
    ComPtr<ID3D11Texture2D> inTex, outTex, staging;
    ComPtr<ID3D11ShaderResourceView> inSrv;
    ComPtr<ID3D11RenderTargetView> outRtv;
    ComPtr<ID3D11Texture2D> motionTex, maskTex;
    ComPtr<ID3D11ShaderResourceView> motionSrv, maskSrv;
    ComPtr<ID3D11Buffer> statsBuf;
    ComPtr<ID3D11ShaderResourceView> statsSrv;
    Size motionCells{};
    uint32_t cellPx = 8;
    uint32_t w = 0, h = 0;

    bool Init(GpuDevice& d, uint32_t W, uint32_t H, const AaSettings& s, std::string& err) {
        dev = &d; w = W; h = H;
        std::wstring e;
        pass = AaPass::Create(d, e);
        if (!pass) { err = "AaPass::Create: " + Narrow(e); return false; }
        pass->SetSettings(s);
        D3D11_TEXTURE2D_DESC td{};
        td.Width = W; td.Height = H; td.MipLevels = 1; td.ArraySize = 1; td.SampleDesc.Count = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        HRESULT hr = d.Device()->CreateTexture2D(&td, nullptr, &inTex);
        if (SUCCEEDED(hr)) hr = d.Device()->CreateShaderResourceView(inTex.Get(), nullptr, &inSrv);
        td.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (SUCCEEDED(hr)) hr = d.Device()->CreateTexture2D(&td, nullptr, &outTex);
        if (SUCCEEDED(hr)) hr = d.Device()->CreateRenderTargetView(outTex.Get(), nullptr, &outRtv);
        td.BindFlags = 0; td.Usage = D3D11_USAGE_STAGING; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (SUCCEEDED(hr)) hr = d.Device()->CreateTexture2D(&td, nullptr, &staging);

        // Synthetic motion field and scene-cut buffer for the temporal checks (same layouts as FrameGenerator).
        motionCells = {(W + cellPx - 1) / cellPx, (H + cellPx - 1) / cellPx};
        D3D11_TEXTURE2D_DESC md{};
        md.Width = motionCells.width; md.Height = motionCells.height; md.MipLevels = 1; md.ArraySize = 2;
        md.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; md.SampleDesc.Count = 1; md.Usage = D3D11_USAGE_DEFAULT;
        md.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (SUCCEEDED(hr)) hr = d.Device()->CreateTexture2D(&md, nullptr, &motionTex);
        if (SUCCEEDED(hr)) hr = d.Device()->CreateShaderResourceView(motionTex.Get(), nullptr, &motionSrv);

        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = 16 * sizeof(uint32_t);
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const uint32_t zeros[16]{};
        D3D11_SUBRESOURCE_DATA bd0{zeros, 0, 0};
        if (SUCCEEDED(hr)) hr = d.Device()->CreateBuffer(&bd, &bd0, &statsBuf);
        if (SUCCEEDED(hr)) {
            D3D11_SHADER_RESOURCE_VIEW_DESC sv{};
            sv.Format = DXGI_FORMAT_R32_UINT;
            sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
            sv.Buffer.NumElements = 16;
            hr = d.Device()->CreateShaderResourceView(statsBuf.Get(), &sv, &statsSrv);
        }

        td.Format = DXGI_FORMAT_R8_UNORM; td.Width = W; td.Height = H; td.MipLevels = td.ArraySize = 1;
        td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT; td.CPUAccessFlags = 0;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        std::vector<uint8_t> zeroMask(static_cast<size_t>(W) * H, 0);
        D3D11_SUBRESOURCE_DATA maskData{zeroMask.data(), W, 0};
        if (SUCCEEDED(hr)) hr = d.Device()->CreateTexture2D(&td, &maskData, &maskTex);
        if (SUCCEEDED(hr)) hr = d.Device()->CreateShaderResourceView(maskTex.Get(), nullptr, &maskSrv);
        if (FAILED(hr)) { err = "texture creation failed"; return false; }
        return true;
    }
    void Upload(const Image& im) { dev->Context()->UpdateSubresource(inTex.Get(), 0, nullptr, im.px.data(), im.w * 4, 0); }
    void UploadMask(const std::vector<uint8_t>& mask) {
        dev->Context()->UpdateSubresource(maskTex.Get(), 0, nullptr, mask.data(), w, 0);
    }

    void SetSceneCut(bool cut) {
        uint32_t stats[16]{};
        stats[5] = cut ? 1u : 0u;
        dev->Context()->UpdateSubresource(statsBuf.Get(), 0, nullptr, stats, 0, 0);
    }
    // Motion is in FRAME pixels, slice 1 = newest -> previous, exactly like MotionFieldView.
    void UploadMotionCells(std::vector<float> cells) {
        const D3D11_BOX box{0, 0, 0, motionCells.width, motionCells.height, 1};
        for (uint32_t sliceIndex = 0; sliceIndex < 2; ++sliceIndex)
            dev->Context()->UpdateSubresource(motionTex.Get(), D3D11CalcSubresource(0, sliceIndex, 1), &box,
                                              cells.data(), motionCells.width * 4 * sizeof(float),
                                              motionCells.width * motionCells.height * 4 * sizeof(float));
        SetSceneCut(false);
    }
    void UploadMotion(float dx, float dy, bool cut = false) {
        std::vector<float> slice(static_cast<size_t>(motionCells.width) * motionCells.height * 4, 0.0f);
        for (uint32_t y = 0; y < motionCells.height; ++y)
            for (uint32_t x = 0; x < motionCells.width; ++x) {
                float* v = slice.data() + (static_cast<size_t>(y) * motionCells.width + x) * 4;
                v[0] = dx; v[1] = dy; v[2] = 1.0f; v[3] = 0.0f;
            }
        UploadMotionCells(std::move(slice));
        SetSceneCut(cut);
    }

    AaMotionInput MotionInput(bool realFrame, bool sceneCut) const {
        AaMotionInput m;
        m.flow = motionSrv.Get();
        m.cells = motionCells;
        m.cellSizePx = static_cast<float>(cellPx);
        m.frameSize = {w, h};
        m.stageScale = 1.0f;
        m.staticMask = maskSrv.Get();
        m.stats = statsSrv.Get();
        m.sceneCutIndex = 5;
        m.sceneCut = sceneCut;
        m.realFrame = realFrame;
        return m;
    }

    bool Apply(const AaMotionInput* motion = nullptr) {
        return pass->Apply(inSrv.Get(), Size{w, h}, outRtv.Get(), Size{w, h},
                           RectI{0, 0, static_cast<int32_t>(w), static_cast<int32_t>(h)}, 1.0f, motion);
    }
    bool Read(Image& out) {
        ID3D11DeviceContext1* ctx = dev->Context();
        ctx->CopyResource(staging.Get(), outTex.Get());
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
        out.Alloc(w, h);
        for (uint32_t y = 0; y < h; ++y)
            std::memcpy(out.Row(y), static_cast<const uint8_t*>(m.pData) + static_cast<size_t>(y) * m.RowPitch, w * 4);
        ctx->Unmap(staging.Get(), 0);
        return true;
    }
    // Runs `frames` passes and drains the queue with a blocking readback, so the pass's own non-blocking timestamp
    // queries are complete when Stats() is read next.
    void Run(int frames, const AaMotionInput* motion = nullptr) {
        for (int i = 0; i < frames; ++i) Apply(motion);
        Image sink;
        Read(sink);
        Apply(motion);
        Read(sink);
    }
};

struct SceneResult {
    std::string name;
    double before = 0, after = 0, ratio = 0;
    double energyRatio = 1.0; // high-pass energy after / before (texture scenes)
    int maxDiff = 0;
    double hudChangedPct = 0;
    int hudMaxDiff = 0;
    float coverage = 0;
    bool ok = false;
};

AaSettings DefaultSettings(const AaBenchOptions& o) {
    AaSettings s;
    s.mode = o.mode == 2 ? AaMode::Directional : o.mode == 3 ? AaMode::Temporal : AaMode::Spatial;
    s.quality = o.quality == 0   ? AaQuality::Performance
              : o.quality == 2   ? AaQuality::Quality
                                 : AaQuality::Balanced;
    s.strength = o.strength >= 0.0f ? o.strength : 0.70f;
    s.edgeThreshold = 0.10f;
    s.edgeThresholdMin = 0.03f;
    s.protectText = o.protectText;
    s.protectHud = o.protectText;
    s.debugView = o.debugView == 1   ? AaDebugView::EdgeMask
                : o.debugView == 2   ? AaDebugView::BlendWeight
                : o.debugView == 3   ? AaDebugView::Split
                : o.debugView == 4   ? AaDebugView::TemporalRefine
                                     : AaDebugView::None;
    return s;
}

// A hard-edged picture that is wider than the test window, so a pan can crop different phases of the same content.
// The slanted band, the 1-px rule inside a bright bar and the small glyph strokes are the features a temporal filter
// must reproject without leaving a trail.
void GenPanBase(uint32_t W, uint32_t H, Image& im) {
    im.Alloc(W, H);
    for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < W; ++x) {
            const float band = static_cast<float>(x) + 0.55f * static_cast<float>(y);
            int v = 26 + static_cast<int>(18.0f * static_cast<float>(y) / std::max(1u, H - 1));
            if (band > 150.0f && band < 194.0f) v = 208;
            if (x > 300 && x < 314) v = 232;
            if (x == 307) v = 18;
            if (x > 430 && x < 526 && y > 70 && y < 138)
                v = (((x / 4) + (y / 4)) & 1u) ? 190 : 44;
            if ((x > 60 && x < 63 && y > 250 && y < 306) ||
                (x > 60 && x < 76 && (y == 250 || y == 266 || y == 282 || y == 305)))
                v = 246;
            if ((x > 120 && x < 123 && y > 190 && y < 230) ||
                (x > 120 && x < 138 && y == 190))
                v = 240;
            SetPx(im, static_cast<int>(x), static_cast<int>(y),
                  static_cast<uint8_t>(std::clamp(v, 0, 255)), static_cast<uint8_t>(std::clamp(v, 0, 255)),
                  static_cast<uint8_t>(std::clamp(v, 0, 255)));
        }
    }
}

Image CropPan(const Image& base, uint32_t offset, uint32_t W, uint32_t H) {
    Image out;
    out.Alloc(W, H);
    for (uint32_t y = 0; y < H; ++y)
        std::memcpy(out.Row(y), base.Row(y) + static_cast<size_t>(offset) * 4, static_cast<size_t>(W) * 4);
    return out;
}

// A rigid zoom/rotation test. The grid and the text-like block are drawn in inverse-transformed base coordinates, so
// every feature follows the transform exactly; the cell field is sampled at cell centres and is therefore an
// accurate (if coarse) approximation. The increments are small enough that the vector changes less than 0.1 px
// across a cell.
enum class TransformKind { Zoom, Rotate };

void GenTransformScene(uint32_t W, uint32_t H, TransformKind kind, int frame, Image& im) {
    im.Alloc(W, H);
    const float cx = W * 0.5f, cy = H * 0.5f;
    const float scale = 1.0f + 0.005f * static_cast<float>(frame);
    const float angle = -0.004f * static_cast<float>(frame); // inverse transform of the current frame
    const float ca = std::cos(angle), sa = std::sin(angle);
    for (uint32_t y = 0; y < H; ++y) {
        for (uint32_t x = 0; x < W; ++x) {
            float dx = static_cast<float>(x) + 0.5f - cx;
            float dy = static_cast<float>(y) + 0.5f - cy;
            float qx, qy;
            if (kind == TransformKind::Zoom) {
                qx = dx / scale + cx;
                qy = dy / scale + cy;
            } else {
                qx = ca * dx - sa * dy + cx;
                qy = sa * dx + ca * dy + cy;
            }
            int v = 28 + static_cast<int>(14.0f * static_cast<float>(y) / std::max(1u, H - 1));
            const float gx = qx - std::floor(qx / 32.0f) * 32.0f;
            const float gy = qy - std::floor(qy / 32.0f) * 32.0f;
            if (gx < 1.5f || gy < 1.5f) v = 225;
            const float band = qx + 0.55f * qy;
            if (band > 170.0f && band < 212.0f) v = 200;
            if (qx > 360.0f && qx < 476.0f && qy > 96.0f && qy < 174.0f)
                v = (((static_cast<int>(qx) / 4) + (static_cast<int>(qy) / 4)) & 1) ? 185 : 42;
            if (qx > 130.0f && qx < 250.0f && qy > 240.0f && qy < 300.0f) {
                const int g = static_cast<int>(qx) % 9;
                if (g == 0 || (static_cast<int>(qy) == 244 || static_cast<int>(qy) == 270))
                    v = 242;
            }
            SetPx(im, static_cast<int>(x), static_cast<int>(y), static_cast<uint8_t>(v),
                  static_cast<uint8_t>(v), static_cast<uint8_t>(v));
        }
    }
}

std::vector<float> TransformField(const Size& cells, float cellPx, uint32_t W, uint32_t H, TransformKind kind,
                                  int prevFrame, int currFrame) {
    std::vector<float> field(static_cast<size_t>(cells.width) * cells.height * 4, 0.0f);
    const float cx = W * 0.5f, cy = H * 0.5f;
    const float scalePrev = 1.0f + 0.005f * static_cast<float>(prevFrame);
    const float scaleCurr = 1.0f + 0.005f * static_cast<float>(currFrame);
    const float anglePrev = 0.004f * static_cast<float>(prevFrame);
    const float angleCurr = 0.004f * static_cast<float>(currFrame);
    const float da = anglePrev - angleCurr;
    const float ca = std::cos(da), sa = std::sin(da);
    for (uint32_t y = 0; y < cells.height; ++y) {
        for (uint32_t x = 0; x < cells.width; ++x) {
            const float px = std::min((static_cast<float>(x) + 0.5f) * cellPx, static_cast<float>(W) - 1.0f);
            const float py = std::min((static_cast<float>(y) + 0.5f) * cellPx, static_cast<float>(H) - 1.0f);
            const float dx = px - cx, dy = py - cy;
            float vx, vy;
            if (kind == TransformKind::Zoom) {
                const float d = scalePrev / scaleCurr - 1.0f;
                vx = dx * d;
                vy = dy * d;
            } else {
                vx = ca * dx - sa * dy - dx;
                vy = sa * dx + ca * dy - dy;
            }
            float* v = field.data() + (static_cast<size_t>(y) * cells.width + x) * 4;
            v[0] = vx;
            v[1] = vy;
            v[2] = 1.0f;
            v[3] = 0.0f;
        }
    }
    return field;
}

// A static one-pixel rule and glyph block over a panning background. The full-resolution mask marks exactly the
// static pixels; the temporal pass must leave them on the spatial result while it reprojects the background.
void GenStaticOverlay(Image& im, std::vector<uint8_t>& mask) {
    mask.assign(static_cast<size_t>(im.w) * im.h, 0);
    const int lineX = static_cast<int>(im.w / 2);
    for (uint32_t y = 0; y < im.h; ++y) {
        SetPx(im, lineX, static_cast<int>(y), 246, 246, 246);
        mask[static_cast<size_t>(y) * im.w + lineX] = 255;
    }
    for (int row = 0; row < 3; ++row) {
        const int y0 = 70 + row * 44;
        for (int g = 0; g < 10; ++g) {
            const int x0 = 52 + g * 42;
            for (int k = 0; k < 8; ++k) {
                const int y = y0 + k;
                SetPx(im, x0, y, 245, 245, 245);
                mask[static_cast<size_t>(y) * im.w + x0] = 255;
            }
            for (int k = 255; k <= 4; ++k) {
                SetPx(im, x0 + k, y0, 245, 245, 245);
                SetPx(im, x0 + k, y0 + 7, 245, 245, 245);
                mask[static_cast<size_t>(y0) * im.w + x0 + k] = 255;
                mask[static_cast<size_t>(y0 + 7) * im.w + x0 + k] = 255;
            }
        }
    }
}

// A one-pixel railing over a panning background. The background moves left by 4 px/frame (the field is +4); the
// railing moves left by 3 px/frame, so the cell vector is one texel wrong at the railing. The railing is not in the
// static mask and is the T3c refinement target.
void GenRailingScene(const Image& base, uint32_t backgroundOffset, int railX, uint32_t W, uint32_t H, Image& out) {
    out = CropPan(base, backgroundOffset, W, H);
    for (uint32_t y = 0; y < H; ++y)
        SetPx(out, railX, static_cast<int>(y), 246, 246, 246);
}

void DilateMask(std::vector<uint8_t>& mask, uint32_t W, uint32_t H, int radius) {
    std::vector<uint8_t> out(mask.size(), 0);
    for (uint32_t y = 0; y < H; ++y)
        for (uint32_t x = 0; x < W; ++x) {
            if (!mask[static_cast<size_t>(y) * W + x]) continue;
            for (int dy = -radius; dy <= radius; ++dy)
                for (int dx = -radius; dx <= radius; ++dx) {
                    const int qx = static_cast<int>(x) + dx, qy = static_cast<int>(y) + dy;
                    if (qx >= 0 && qy >= 0 && qx < static_cast<int>(W) && qy < static_cast<int>(H))
                        out[static_cast<size_t>(qy) * W + qx] = 1;
                }
        }
    mask.swap(out);
}

// Temporal T3a gates. These are deliberately about ghosting and stability, not about beating the spatial result: the
// first tier has no jitter, so it can stabilise motion but cannot supersample a still camera.
int RunTemporalChecks(const AaBenchOptions& o, GpuDevice& dev, std::string& err) {
    const uint32_t W = 640, H = 360, margin = 64;
    AaSettings temporal = DefaultSettings(o);
    temporal.mode = AaMode::Temporal;
    AaSettings spatial = temporal;
    spatial.mode = AaMode::Spatial;

    Harness ht, hs;
    if (!ht.Init(dev, W, H, temporal, err) || !hs.Init(dev, W, H, spatial, err)) {
        printf("error: temporal harness: %s\n", err.c_str());
        return 1;
    }

    Image base;
    GenPanBase(W + margin, H, base);
    int failures = 0;
    auto print = [](const char* name, double mean, int max, double changed, bool ok) {
        printf("  %-24s mean %6.3f  max %3d/255  changed %5.2f %%  %s\n", name, mean, max, changed,
               ok ? "pass" : "FAIL");
    };

    // 1. Static flicker: with zero motion the history must settle to the spatial result and stop changing.
    ht.pass->Reset();
    Image cur, prev, spatialOut;
    double flickerMean = 0.0;
    int flickerMax = 0, flickerFrames = 0;
    ht.Upload(CropPan(base, 16, W, H));
    ht.UploadMotion(0, 0, false);
    AaMotionInput still = ht.MotionInput(true, false);
    for (int i = 0; i < 6; ++i) {
        if (!ht.Apply(&still) || !ht.Read(cur)) { printf("error: temporal static Apply/read failed\n"); return 1; }
        if (i >= 2) {
            const PixelChangeStats d = PixelChange(prev, cur, 8);
            flickerMean += d.meanAbs;
            flickerMax = std::max(flickerMax, d.maxDiff);
            ++flickerFrames;
        }
        prev = cur;
    }
    flickerMean /= std::max(1, flickerFrames);
    print("static flicker", flickerMean, flickerMax, 0.0, flickerMean <= 0.05 && flickerMax <= 1);
    if (!(flickerMean <= 0.05 && flickerMax <= 1)) ++failures;

    // 2. Exact pan: the window advances 4 px per frame, so content moves left by 4. The current -> previous vector is
    // therefore +4. Reprojection is exact, so temporal output must match the spatial result without a trail.
    ht.pass->Reset();
    double exactMean = 0.0, exactChanged = 0.0;
    int exactMax = 0, exactFrames = 0;
    for (int i = 0; i < 6; ++i) {
        const Image frame = CropPan(base, 16 + static_cast<uint32_t>(4 * i), W, H);
        ht.Upload(frame);
        hs.Upload(frame);
        ht.UploadMotion(4.0f, 0.0f, false);
        AaMotionInput m = ht.MotionInput(true, false);
        if (!ht.Apply(&m) || !ht.Read(cur) || !hs.Apply() || !hs.Read(spatialOut)) {
            printf("error: exact-pan Apply/read failed\n"); return 1;
        }
        if (i >= 1) {
            const PixelChangeStats d = PixelChange(spatialOut, cur, 8);
            exactMean += d.meanAbs;
            exactMax = std::max(exactMax, d.maxDiff);
            exactChanged += d.changedPct;
            ++exactFrames;
        }
    }
    exactMean /= std::max(1, exactFrames);
    exactChanged /= std::max(1, exactFrames);
    const AaStats afterExact = ht.pass->Stats();
    const bool exactOk = exactMean <= 1.5 && exactMax <= 24 && exactChanged <= 5.0 && afterExact.historyFrames >= 2;
    print("exact pan (4 px)", exactMean, exactMax, exactChanged, exactOk);
    if (!exactOk) ++failures;

    // 3. Mismatch guard: the same motion, but deliberately zero vectors. The clamp and centre test must reject the
    // stale history so the temporal output stays on the spatial result instead of dragging a 4 px trail.
    ht.pass->Reset();
    double mismatchMean = 0.0, mismatchChanged = 0.0;
    int mismatchMax = 0, mismatchFrames = 0;
    for (int i = 0; i < 6; ++i) {
        const Image frame = CropPan(base, 16 + static_cast<uint32_t>(4 * i), W, H);
        ht.Upload(frame);
        hs.Upload(frame);
        ht.UploadMotion(0, 0, false);
        AaMotionInput m = ht.MotionInput(true, false);
        if (!ht.Apply(&m) || !ht.Read(cur) || !hs.Apply() || !hs.Read(spatialOut)) {
            printf("error: mismatch Apply/read failed\n"); return 1;
        }
        if (i >= 1) {
            const PixelChangeStats d = PixelChange(spatialOut, cur, 8);
            mismatchMean += d.meanAbs;
            mismatchMax = std::max(mismatchMax, d.maxDiff);
            mismatchChanged += d.changedPct;
            ++mismatchFrames;
        }
        if (o.saveImages && !o.outDir.empty() && i == 5) {
            std::error_code ec;
            fs::create_directories(o.outDir, ec);
            WritePng((o.outDir / "temporal_mismatch.png").wstring(), cur, err);
            WritePng((o.outDir / "spatial_mismatch.png").wstring(), spatialOut, err);
        }
    }
    mismatchMean /= std::max(1, mismatchFrames);
    mismatchChanged /= std::max(1, mismatchFrames);
    const bool mismatchOk = mismatchMean <= 0.5 && mismatchMax <= 8 && mismatchChanged <= 1.0;
    print("mismatch guard (0 px)", mismatchMean, mismatchMax, mismatchChanged, mismatchOk);
    if (!mismatchOk) ++failures;

    // 4. Scene cut: no blend across an unrelated frame; the spatial result is shown and history restarts.
    Image cutFrame = CropPan(base, 16, W, H);
    for (size_t i = 0; i < cutFrame.px.size(); i += 4) {
        cutFrame.px[i + 0] = static_cast<uint8_t>(255 - cutFrame.px[i + 0]);
        cutFrame.px[i + 1] = static_cast<uint8_t>(255 - cutFrame.px[i + 1]);
        cutFrame.px[i + 2] = static_cast<uint8_t>(255 - cutFrame.px[i + 2]);
    }
    ht.Upload(cutFrame);
    hs.Upload(cutFrame);
    ht.UploadMotion(0, 0, true);
    AaMotionInput cut = ht.MotionInput(true, false); // exercise the same-frame GPU flag without the CPU fallback
    const bool cutApply = ht.Apply(&cut) && ht.Read(cur) && hs.Apply() && hs.Read(spatialOut);
    const PixelChangeStats cutDiff = cutApply ? PixelChange(spatialOut, cur, 8) : PixelChangeStats{};
    const bool cutOk = cutApply && cutDiff.maxDiff <= 1;
    print("scene cut", cutDiff.meanAbs, cutDiff.maxDiff, cutDiff.changedPct, cutOk);
    if (!cutOk) ++failures;

    // 5. Generated frame: spatial only and the history from the last real frame is left alone.
    ht.Upload(CropPan(base, 16 + 4, W, H));
    hs.Upload(CropPan(base, 16 + 4, W, H));
    ht.UploadMotion(4, 0, false);
    AaMotionInput generated = ht.MotionInput(false, false);
    const auto historyBeforeGenerated = ht.pass->Stats().historyFrames;
    const bool genApply = ht.Apply(&generated) && ht.Read(cur) && hs.Apply() && hs.Read(spatialOut);
    const PixelChangeStats genDiff = genApply ? PixelChange(spatialOut, cur, 8) : PixelChangeStats{};
    const bool genOk = genApply && genDiff.maxDiff <= 1 &&
                       ht.pass->Stats().historyFrames == historyBeforeGenerated;
    print("generated frame (spatial)", genDiff.meanAbs, genDiff.maxDiff, genDiff.changedPct, genOk);
    if (!genOk) ++failures;

    // 6. No motion at all: the spatial result is shown and the pass says why; history is not left stale.
    const bool fallbackApply = ht.Apply(nullptr) && ht.Read(cur) && hs.Apply() && hs.Read(spatialOut);
    const PixelChangeStats fallbackDiff = fallbackApply ? PixelChange(spatialOut, cur, 8) : PixelChangeStats{};
    const AaStats fallbackStats = ht.pass->Stats();
    const bool fallbackOk = fallbackApply && fallbackDiff.maxDiff <= 1 && fallbackStats.modeInEffect == AaMode::Spatial &&
                             !fallbackStats.reason.empty() && fallbackStats.historyFrames == 0;
    print("no motion fallback", fallbackDiff.meanAbs, fallbackDiff.maxDiff, fallbackDiff.changedPct, fallbackOk);
    if (!fallbackOk) ++failures;

    // 7. Rigid zoom and rotation. The field is the exact cell-centre transform, so this isolates the cost of the
    // 8-px cell grid on a spatially varying motion, not a wrong vector.
    auto runTransform = [&](TransformKind kind, const char* name, const char* tag, double meanGate, int maxGate,
                            double changedGate) {
        ht.pass->Reset();
        double mean = 0.0, changed = 0.0;
        int maxDiff = 0, frames = 0;
        for (int i = 0; i < 9; ++i) {
            Image frame;
            GenTransformScene(W, H, kind, i, frame);
            ht.Upload(frame);
            hs.Upload(frame);
            if (i == 0) {
                ht.UploadMotionCells(std::vector<float>(static_cast<size_t>(ht.motionCells.width) *
                                                        ht.motionCells.height * 4, 0.0f));
            } else {
                ht.UploadMotionCells(TransformField(ht.motionCells, static_cast<float>(ht.cellPx), W, H, kind,
                                                    i - 1, i));
            }
            AaMotionInput m = ht.MotionInput(true, false);
            if (!ht.Apply(&m) || !ht.Read(cur) || !hs.Apply() || !hs.Read(spatialOut)) {
                printf("error: %s Apply/read failed\n", name);
                ++failures;
                return;
            }
            if (i >= 2) {
                // Count a pixel as changed only beyond a 2/255 difference: bilinear history sampling leaves
                // one-level rounding on many pixels, which is not a ghost or a visible change.
                const PixelChangeStats d = PixelChange(spatialOut, cur, 8, 2);
                mean += d.meanAbs;
                maxDiff = std::max(maxDiff, d.maxDiff);
                changed += d.changedPct;
                ++frames;
            }
            if (o.saveImages && !o.outDir.empty() && i == 8) {
                std::error_code ec;
                fs::create_directories(o.outDir, ec);
                WritePng((o.outDir / (std::string("temporal_") + tag + ".png")).wstring(), cur, err);
                WritePng((o.outDir / (std::string("spatial_") + tag + ".png")).wstring(), spatialOut, err);
            }
        }
        mean /= std::max(1, frames);
        changed /= std::max(1, frames);
        const bool ok = mean <= meanGate && maxDiff <= maxGate && changed <= changedGate;
        print(name, mean, maxDiff, changed, ok);
        if (!ok) ++failures;
    };
    runTransform(TransformKind::Zoom, "zoom (0.5%/frame)", "zoom", 2.5, 40, 8.0);
    runTransform(TransformKind::Rotate, "rotation (0.23 deg/frame)", "rotate", 2.5, 40, 8.0);

    // 8. Stop/start: exact pan, hold, then resume. The field is zero on the held frames and +4 on the moving ones.
    ht.pass->Reset();
    double stopMean = 0.0, stopChanged = 0.0;
    int stopMax = 0, stopFrames = 0;
    const int offsets[12] = {16, 20, 24, 28, 28, 28, 28, 28, 28, 32, 36, 40};
    for (int i = 0; i < 12; ++i) {
        const Image frame = CropPan(base, static_cast<uint32_t>(offsets[i]), W, H);
        ht.Upload(frame);
        hs.Upload(frame);
        const float dx = (i > 0 && offsets[i] != offsets[i - 1]) ? 4.0f : 0.0f;
        ht.UploadMotion(dx, 0, false);
        AaMotionInput m = ht.MotionInput(true, false);
        if (!ht.Apply(&m) || !ht.Read(cur) || !hs.Apply() || !hs.Read(spatialOut)) {
            printf("error: stop/start Apply/read failed\n");
            ++failures;
            break;
        }
        if (i >= 2) {
            const PixelChangeStats d = PixelChange(spatialOut, cur, 8);
            stopMean += d.meanAbs;
            stopMax = std::max(stopMax, d.maxDiff);
            stopChanged += d.changedPct;
            ++stopFrames;
        }
    }
    stopMean /= std::max(1, stopFrames);
    stopChanged /= std::max(1, stopFrames);
    const bool stopOk = stopFrames == 10 && stopMean <= 0.5 && stopMax <= 8 && stopChanged <= 1.0;
    print("stop/start (4 px hold)", stopMean, stopMax, stopChanged, stopOk);
    if (!stopOk) ++failures;

    // 9. Static overlay (1-px rule and glyphs) over a pan. The generator mask must keep the protected pixels on the
    // spatial result; a 4-px band around them measures a reprojected trail.
    ht.pass->Reset();
    double hudMean = 0.0, bandMean = 0.0;
    int hudMax = 0, bandMax = 0, hudFrames = 0;
    for (int i = 0; i < 7; ++i) {
        Image frame = CropPan(base, 16 + static_cast<uint32_t>(4 * i), W, H);
        std::vector<uint8_t> mask;
        GenStaticOverlay(frame, mask);
        std::vector<uint8_t> band = mask;
        DilateMask(band, W, H, 4);
        ht.Upload(frame);
        hs.Upload(frame);
        ht.UploadMask(mask);
        ht.UploadMotion(4, 0, false);
        AaMotionInput m = ht.MotionInput(true, false);
        if (!ht.Apply(&m) || !ht.Read(cur) || !hs.Apply() || !hs.Read(spatialOut)) {
            printf("error: HUD Apply/read failed\n");
            ++failures;
            break;
        }
        if (i >= 1) {
            const MaskChange a = MaskPixelChange(spatialOut, cur, mask);
            const MaskChange b = MaskPixelChange(spatialOut, cur, band);
            hudMean += a.meanAbs;
            hudMax = std::max(hudMax, a.maxDiff);
            bandMean += b.meanAbs;
            bandMax = std::max(bandMax, b.maxDiff);
            ++hudFrames;
        }
        if (o.saveImages && !o.outDir.empty() && i == 6) {
            std::error_code ec;
            fs::create_directories(o.outDir, ec);
            WritePng((o.outDir / "temporal_hud.png").wstring(), cur, err);
            WritePng((o.outDir / "spatial_hud.png").wstring(), spatialOut, err);
        }
    }
    hudMean /= std::max(1, hudFrames);
    bandMean /= std::max(1, hudFrames);
    const bool hudOk = hudFrames == 6 && hudMax <= 1 && hudMean <= 0.05 && bandMean <= 0.5 && bandMax <= 16;
    printf("  %-24s band mean %6.3f  band max %3d  protected max %3d  %s\n", "HUD/thin overlay (4 px)", bandMean,
           bandMax, hudMax, hudOk ? "pass" : "FAIL");
    if (!hudOk) ++failures;

    // 10. Unmasked moving 1-px railing: background +4 px/frame, railing +3 px/frame. The field is one texel wrong at
    // the railing; T3c should refine it and must not leave a trail.
    ht.pass->Reset();
    std::vector<uint8_t> zeroMask(static_cast<size_t>(W) * H, 0);
    double railMean = 0.0, railChanged = 0.0;
    int railMax = 0, railFrames = 0, railX = 0;
    Image lastRail;
    for (int i = 0; i < 7; ++i) {
        const uint32_t offset = 16 + static_cast<uint32_t>(4 * i);
        railX = 100 - 3 * i;
        Image frame;
        GenRailingScene(base, offset, railX, W, H, frame);
        std::vector<uint8_t> band(static_cast<size_t>(W) * H, 0);
        for (uint32_t y = 0; y < H; ++y)
            for (int x = std::max(0, railX - 4); x <= std::min<int>(static_cast<int>(W) - 1, railX + 4); ++x)
                band[static_cast<size_t>(y) * W + x] = 1;
        ht.Upload(frame);
        hs.Upload(frame);
        ht.UploadMask(zeroMask);
        ht.UploadMotion(4, 0, false);
        AaMotionInput m = ht.MotionInput(true, false);
        if (!ht.Apply(&m) || !ht.Read(cur) || !hs.Apply() || !hs.Read(spatialOut)) {
            printf("error: railing Apply/read failed\n");
            ++failures;
            break;
        }
        if (i >= 2) {
            const MaskChange d = MaskPixelChange(spatialOut, cur, band);
            railMean += d.meanAbs;
            railMax = std::max(railMax, d.maxDiff);
            railChanged += d.changedPct;
            ++railFrames;
        }
        lastRail = std::move(frame);
        if (o.saveImages && !o.outDir.empty() && i == 6) {
            std::error_code ec;
            fs::create_directories(o.outDir, ec);
            WritePng((o.outDir / "temporal_railing.png").wstring(), cur, err);
            WritePng((o.outDir / "spatial_railing.png").wstring(), spatialOut, err);
        }
    }
    railMean /= std::max(1, railFrames);
    railChanged /= std::max(1, railFrames);

    // Prove the T3c path is doing work: the debug view marks pixels where the 3x3 refinement beat the cell vector.
    AaSettings debug = temporal;
    debug.debugView = AaDebugView::TemporalRefine;
    ht.pass->SetSettings(debug);
    Image debugOut;
    for (int k = 0; k < 2; ++k) {
        ht.Upload(lastRail);
        ht.UploadMask(zeroMask);
        ht.UploadMotion(4, 0, false);
        AaMotionInput m = ht.MotionInput(true, false);
        if (!ht.Apply(&m)) { printf("error: railing debug Apply failed\n"); ++failures; break; }
    }
    int refined = 0;
    if (ht.Read(debugOut)) {
        for (size_t k = 0; k < debugOut.px.size(); k += 4)
            if (debugOut.px[k + 2] > 128) ++refined;
        if (o.saveImages && !o.outDir.empty()) {
            std::error_code ec;
            fs::create_directories(o.outDir, ec);
            WritePng((o.outDir / "temporal_refine.png").wstring(), debugOut, err);
        }
    }
    const bool railOk = railFrames == 5 && railMean <= 0.5 && railMax <= 16 && railChanged <= 5.0 && refined > 0;
    printf("  %-24s band mean %6.3f  band max %3d  changed %5.2f %%  refined %4d  %s\n", "railing (1px, +3 vs +4)",
           railMean, railMax, railChanged, refined, railOk ? "pass" : "FAIL");
    if (!railOk) ++failures;

    // 11. T3d generated-frame policy: a generated frame must return the spatial result and must not update history.
    // Compare a real -> real -> real reference against real -> real -> generated -> real. If the generated frame
    // polluted the history, the final real output would differ from the reference.
    {
        Harness ref, withGen, spatialGen;
        if (!ref.Init(dev, W, H, temporal, err) || !withGen.Init(dev, W, H, temporal, err) ||
            !spatialGen.Init(dev, W, H, spatial, err)) {
            printf("error: T3d harness: %s\n", err.c_str());
            ++failures;
        } else {
            auto applyReal = [&](Harness& h, uint32_t offset) {
                h.Upload(CropPan(base, offset, W, H));
                h.UploadMotion(4, 0, false);
                AaMotionInput m = h.MotionInput(true, false);
                return h.Apply(&m);
            };
            const uint32_t a = 16, b = 20, c = 24, generatedOffset = 48;
            Image refOut, testOut, generatedOut, spatialGenerated;
            bool ok = applyReal(ref, a) && applyReal(ref, b) && applyReal(ref, c) && ref.Read(refOut);
            ok = ok && applyReal(withGen, a) && applyReal(withGen, b);
            if (ok) {
                withGen.Upload(CropPan(base, generatedOffset, W, H));
                withGen.UploadMotion(4, 0, false);
                AaMotionInput g = withGen.MotionInput(false, false);
                ok = withGen.Apply(&g) && withGen.Read(generatedOut);
            }
            const uint32_t afterGenerated = withGen.pass->Stats().historyFrames;
            ok = ok && applyReal(withGen, c) && withGen.Read(testOut);
            const uint32_t afterReal = withGen.pass->Stats().historyFrames;
            spatialGen.Upload(CropPan(base, generatedOffset, W, H));
            ok = ok && spatialGen.Apply() && spatialGen.Read(spatialGenerated);
            if (ok) {
                const int realDiff = MaxDifference(refOut, testOut);
                const int generatedDiff = MaxDifference(generatedOut, spatialGenerated);
                const bool policyOk = realDiff <= 1 && generatedDiff <= 1 && afterGenerated == 2 && afterReal == 3;
                printf("  %-24s real-after-generated max %3d  history %u -> %u  generated spatial max %3d  %s\n",
                       "generated policy", realDiff, afterGenerated, afterReal, generatedDiff,
                       policyOk ? "pass" : "FAIL");
                if (!policyOk) ++failures;
            } else {
                printf("error: generated policy Apply/read failed\n");
                ++failures;
            }
        }
    }

    // Moving-mode timing at the two budget resolutions. The static timing loop elsewhere takes the refinement
    // early-out; this loop runs the actual railing and zoom fields so the 3x3 search is exercised where it matters.
    auto measureMoving = [&](uint32_t MW, uint32_t MH, bool railing, const AaSettings& settings, double& outMs) {
        Harness mh;
        if (!mh.Init(dev, MW, MH, settings, err)) {
            printf("error: moving temporal harness %ux%u: %s\n", MW, MH, err.c_str());
            return false;
        }
        Image base;
        if (railing) GenPanBase(MW + 256, MH, base);
        const int frames = 40;
        for (int i = 0; i < frames; ++i) {
            Image frame;
            if (railing) {
                GenRailingScene(base, 64 + static_cast<uint32_t>(4 * i), static_cast<int>(MW / 2) - 3 * i, MW, MH,
                                frame);
                mh.UploadMotion(4, 0, false);
            } else {
                GenTransformScene(MW, MH, TransformKind::Zoom, i, frame);
                if (i == 0)
                    mh.UploadMotionCells(std::vector<float>(static_cast<size_t>(mh.motionCells.width) *
                                                            mh.motionCells.height * 4, 0.0f));
                else
                    mh.UploadMotionCells(TransformField(mh.motionCells, static_cast<float>(mh.cellPx), MW, MH,
                                                        TransformKind::Zoom, i - 1, i));
            }
            mh.Upload(frame);
            AaMotionInput m = mh.MotionInput(true, false);
            if (!mh.Apply(&m)) {
                printf("error: moving temporal %s Apply failed\n", railing ? "railing" : "zoom");
                return false;
            }
        }
        Image sink;
        if (!mh.Read(sink)) return false;
        outMs = mh.pass->Stats().gpuMs;
        return true;
    };
    double rail1080 = 0.0, rail1440 = 0.0, zoom1080 = 0.0, zoom1440 = 0.0;
    double zoomSpatial1080 = 0.0, zoomSpatial1440 = 0.0;
    double zoomPerf1080 = 0.0, zoomPerf1440 = 0.0;
    AaSettings temporalPerf = temporal;
    temporalPerf.quality = AaQuality::Performance;
    const bool movingOk = measureMoving(1920, 1080, true, temporal, rail1080) &&
                          measureMoving(2560, 1440, true, temporal, rail1440) &&
                          measureMoving(1920, 1080, false, temporal, zoom1080) &&
                          measureMoving(2560, 1440, false, temporal, zoom1440) &&
                          measureMoving(1920, 1080, false, spatial, zoomSpatial1080) &&
                          measureMoving(2560, 1440, false, spatial, zoomSpatial1440) &&
                          measureMoving(1920, 1080, false, temporalPerf, zoomPerf1080) &&
                          measureMoving(2560, 1440, false, temporalPerf, zoomPerf1440);
    if (movingOk) {
        const double delta1080 = zoom1080 - zoomSpatial1080;
        const double delta1440 = zoom1440 - zoomSpatial1440;
        const bool deltaOk = delta1080 <= 0.12 && delta1440 <= 0.20;
        printf("  moving railing timing  1080p %6.3f ms  1440p %6.3f ms  %s\n", rail1080, rail1440,
               (rail1080 <= 0.3 && rail1440 <= 0.6) ? "pass" : "FAIL");
        printf("  moving zoom whole      1080p %6.3f ms  1440p %6.3f ms  (edge-dense stress)\n", zoom1080, zoom1440);
        printf("  moving zoom spatial    1080p %6.3f ms  1440p %6.3f ms\n", zoomSpatial1080, zoomSpatial1440);
        printf("  moving zoom delta      1080p %6.3f ms  1440p %6.3f ms  %s\n", delta1080, delta1440,
               deltaOk ? "pass" : "FAIL");
        printf("  moving zoom perf       1080p %6.3f ms  1440p %6.3f ms\n", zoomPerf1080, zoomPerf1440);
        if (rail1080 > 0.3 || rail1440 > 0.6 || !deltaOk) ++failures;
    } else {
        ++failures;
    }

    // With an independently estimated field, the first real frame seeds history and the next real frame uses it.
    std::wstring motionError;
    auto estimator = MotionEstimator::Create(dev, motionError, false);
    if (!estimator) {
        printf("  standalone motion: %s\n", Narrow(motionError).c_str());
        return failures + 1;
    }
    FrameGenSettings motionSettings;
    motionSettings.flowScale = 0.25f;
    motionSettings.preciseMotion = true;
    estimator->SetSettings(motionSettings);
    ht.pass->SetSettings(temporal);
    ht.pass->Reset();
    // Odd content size and a letterbox exercise rounded cell grids and non-zero motion origin.
    const RectI content{7, 9, static_cast<int32_t>(W) - 6, static_cast<int32_t>(H) - 8};
    bool standaloneOk = true;
    for (int i = 0; i < 2; ++i) {
        const Image frame = CropPan(base, 16 + static_cast<uint32_t>(4 * i), W, H);
        ht.Upload(frame);
        if (!estimator->PushFrame(ht.inTex.Get(), content, i + 1)) {
            standaloneOk = false;
            break;
        }
        const auto field = estimator->MotionField();
        AaMotionInput input;
        input.flow = field.flow;
        input.cells = field.cells;
        input.cellSizePx = field.cellSizePx;
        input.frameSize = estimator->FrameSize();
        input.staticMask = field.staticMask;
        input.stats = field.stats;
        input.sceneCutIndex = field.sceneCutIndex;
        input.seedHistory = true;
        const Size size{W, H};
        if (field.valid != (i == 1) || !ht.pass->Apply(ht.inSrv.Get(), size, ht.outRtv.Get(), size, content, 1.0f, &input) ||
            !ht.Read(cur) || ht.pass->Stats().historyFrames != static_cast<uint32_t>(i + 1)) {
            standaloneOk = false;
            break;
        }
        for (int y = 0; y < static_cast<int>(H); ++y) {
            for (int x = 0; x < static_cast<int>(W); ++x) {
                if (x >= content.left && x < content.right && y >= content.top && y < content.bottom) continue;
                const size_t offset = (static_cast<size_t>(y) * W + x) * 4;
                standaloneOk &= std::memcmp(frame.px.data() + offset, cur.px.data() + offset, 4) == 0;
            }
        }
    }
    printf("  %-24s %s\n", "standalone motion/letterbox", standaloneOk ? "pass" : "FAIL");
    if (!standaloneOk) ++failures;

    // A small flat-region tint can pass the centre-distance test. The 3x3 range must still clamp it.
    ht.pass->Reset();
    ht.UploadMotion(0.0f, 0.0f);
    Image flat;
    flat.Alloc(W, H);
    for (size_t p = 0; p < flat.px.size(); p += 4) {
        flat.px[p] = flat.px[p + 1] = flat.px[p + 2] = 116;
        flat.px[p + 3] = 255;
    }
    ht.Upload(flat);
    const bool seeded = ht.Apply(&still);
    for (size_t p = 0; p < flat.px.size(); p += 4)
        flat.px[p] = flat.px[p + 1] = flat.px[p + 2] = 100;
    ht.Upload(flat);
    const bool clampOk = seeded && ht.Apply(&still) && ht.Read(cur) && cur.px == flat.px;
    printf("  %-24s %s\n", "neighbourhood clamp", clampOk ? "pass" : "FAIL");
    if (!clampOk) ++failures;

    printf("  temporal history: %u real frame(s) after the exact pan; mode in effect now: %s\n",
           afterExact.historyFrames, fallbackStats.modeInEffect == AaMode::Spatial ? "Spatial (fallback)" : "Temporal");
    return failures;
}

} // namespace

int RunAaBench(const AaBenchOptions& o, const AdapterInfo& adapter) {
    std::string err;
    std::wstring werr;
    auto dev = GpuDevice::Create(&adapter.luid, werr);
    if (!dev) {
        printf("error: adapter '%s': %s\n", Narrow(adapter.name).c_str(), Narrow(werr).c_str());
        return 1;
    }
    printf("\n-- Adapter: %s (VEN_%04X DEV_%04X)\n", Narrow(adapter.name).c_str(), adapter.vendorId, adapter.deviceId);
    const AaSettings def = DefaultSettings(o);
    printf("Anti-aliasing: %s, %s, strength %.2f, edge threshold %.2f, floor %.2f, text protection %s.\n",
           def.mode == AaMode::Directional ? "Directional prototype"
           : def.mode == AaMode::Temporal ? "Temporal T3a (static scenes use Spatial)" : "Spatial",
           def.quality == AaQuality::Performance ? "Performance"
           : def.quality == AaQuality::Quality   ? "Quality" : "Balanced",
           static_cast<double>(def.strength), static_cast<double>(def.edgeThreshold),
           static_cast<double>(def.edgeThresholdMin), def.protectText ? "on" : "off");
    printf("Synthetic scenes %ux%u, hard (aliased) edges, one frame each. Measurements are of this filter only.\n\n",
           1280u, 720u);

    const uint32_t W = 1280, H = 720;
    std::vector<Scene> scenes;
    {
        for (float a : {20.0f, 30.0f, 45.0f, 60.0f, 70.0f, 135.0f}) {
            Scene s;
            s.name = "edge_" + std::to_string(static_cast<int>(a));
            s.kind = Kind::Edge;
            GenEdge(W, H, a, s.img);
            scenes.push_back(std::move(s));
        }
        for (float a : {0.0f, 90.0f}) {
            Scene s;
            s.name = "exact_" + std::to_string(static_cast<int>(a));
            s.kind = Kind::Exact;
            GenEdge(W, H, a, s.img);
            scenes.push_back(std::move(s));
        }
        Scene lines; lines.name = "thin_lines"; lines.kind = Kind::Lines; GenLines(W, H, lines.img); scenes.push_back(std::move(lines));
        Scene hud; hud.name = "text_hud"; hud.kind = Kind::Hud; GenTextHud(W, H, hud); scenes.push_back(std::move(hud));
        // A 4-px checker is "fine texture": above staircase scale, so a correct filter must leave it alone. The 2-px
        // checker is measured and printed but not judged: at that period every pixel is a staircase corner, so a filter
        // that resolves 2-px steps necessarily smooths it (see BENCHMARKS.md).
        Scene tex; tex.name = "texture_4px"; tex.kind = Kind::Texture; GenTexture(W, H, 4, tex.img); scenes.push_back(std::move(tex));
        Scene tex2; tex2.name = "texture_2px"; tex2.kind = Kind::TextureInfo; GenTexture(W, H, 2, tex2.img); scenes.push_back(std::move(tex2));
        Scene grad; grad.name = "gradient"; grad.kind = Kind::Gradient; GenGradient(W, H, grad.img); scenes.push_back(std::move(grad));
    }

    Harness h;
    if (!h.Init(*dev, W, H, DefaultSettings(o), err)) {
        printf("error: %s\n", err.c_str());
        return 1;
    }

    std::vector<SceneResult> results;
    int failures = 0;
    for (const Scene& s : scenes) {
        h.Upload(s.img);
        if (!h.Apply()) {
            printf("error: %s: Apply failed\n", s.name.c_str());
            ++failures;
            continue;
        }
        Image out;
        if (!h.Read(out)) {
            printf("error: %s: readback failed\n", s.name.c_str());
            ++failures;
            continue;
        }
        SceneResult r;
        r.name = s.name;
        r.maxDiff = MaxDifference(s.img, out);
        // The coverage detector reads back with a lag and is smoothed over frames; reset it so each scene is measured
        // on its own.
        h.pass->Reset();
        h.Run(40);
        r.coverage = h.pass->Stats().edgeCoverage;
        switch (s.kind) {
        case Kind::Edge:
            r.before = MeanMaxStep(s.img);
            r.after = MeanMaxStep(out);
            r.ratio = r.before > 0.0 ? r.after / r.before : 1.0;
            r.ok = r.ratio <= 0.80; // at least 20 % off the strongest step in a scanline
            break;
        case Kind::Exact:
            r.before = MeanMaxStep(s.img);
            r.after = MeanMaxStep(out);
            r.ratio = r.before > 0.0 ? r.after / r.before : 1.0;
            r.ok = r.ratio >= 0.98; // an edge the pixel grid already resolves must not be softened
            break;
        case Kind::Texture:
        case Kind::TextureInfo:
            // Two measures. Luma standard deviation is the fair contrast measure; the 4-neighbour Laplacian is the
            // high-frequency energy that a blur removes. The 2-px checker is printed but not judged (every pixel of it
            // is a staircase corner), and both must survive on the 4-px checker that stands in for fine texture.
            r.before = LumaStdDev(s.img);
            r.after = LumaStdDev(out);
            r.ratio = r.before > 0.0 ? r.after / r.before : 1.0;
            {
                const double e0 = HighPassEnergy(s.img), e1 = HighPassEnergy(out);
                r.energyRatio = e0 > 0.0 ? e1 / e0 : 1.0;
            }
            r.ok = s.kind == Kind::TextureInfo || (r.ratio >= 0.95 && r.energyRatio >= 0.90);
            break;
        case Kind::Lines: {
            // One-pixel line pixels are every 8th column/row; measure their mean luma.
            std::vector<uint8_t> mask(static_cast<size_t>(W) * H, 0);
            for (uint32_t y = 0; y < H; ++y)
                for (uint32_t x = 0; x < W; ++x)
                    if (x % 8 == 0 || y % 8 == 0) mask[static_cast<size_t>(y) * W + x] = 1;
            r.before = MeanLuma(s.img, mask);
            r.after = MeanLuma(out, mask);
            r.ratio = r.before > 0.0 ? r.after / r.before : 1.0;
            r.ok = r.ratio >= 0.90; // strokes keep at least 90 % of their luma
            break;
        }
        case Kind::Hud: {
            const HudResult hr = HudDifference(s.img, out, s.hud);
            r.hudChangedPct = hr.total ? 100.0 * static_cast<double>(hr.changed) / static_cast<double>(hr.total) : 0.0;
            r.hudMaxDiff = hr.maxDiff;
            // The thin-stroke guard protects one-texel strokes and their immediate surroundings. On this scene (small
            // text over a busy 2 px checker) the stroke pixels must stay effectively unchanged: mean luma >= 99 %,
            // at most 1 % of them may change at all, and no stroke pixel may move by more than 64/255. This is the
            // objective form of the HUD/text requirement; the earlier FXAA-style builds failed it.
            const double before = MeanLuma(s.img, s.hud);
            const double after = MeanLuma(out, s.hud);
            r.before = before;
            r.after = after;
            r.ratio = before > 0.0 ? after / before : 1.0;
            r.ok = r.hudChangedPct <= 1.0 && r.ratio >= 0.99 && r.hudMaxDiff <= 64;
            break;
        }
        case Kind::Gradient:
            r.ok = r.maxDiff <= 4;
            break;
        }
        if (!r.ok) ++failures;
        if (o.saveImages && !o.outDir.empty()) {
            std::error_code ec;
            fs::create_directories(o.outDir, ec);
            WritePng((o.outDir / (s.name + "_in.png")).wstring(), s.img, err);
            WritePng((o.outDir / (s.name + "_aa.png")).wstring(), out, err);
        }
        results.push_back(std::move(r));
    }

    if (o.mode == 3) {
        printf("\nTemporal T3a checks (640x360, synthetic cell field, ghosting/flicker gates):\n");
        failures += RunTemporalChecks(o, *dev, err);
    }

    // GPU time on a busy, texture-like picture at the two target resolutions (median of the pass's own timestamps).
    struct TimingRow { std::string size; double gpuMs = 0; float coverage = 0; };
    std::vector<TimingRow> timing;
    if (o.timing) {
        for (const auto& [tw, th] : {std::pair<uint32_t, uint32_t>{1920, 1080}, {2560, 1440}}) {
            Harness th2;
            if (!th2.Init(*dev, tw, th, DefaultSettings(o), err)) { printf("error: %s\n", err.c_str()); ++failures; continue; }
            Scene busy;
            GenTextHud(tw, th, busy);
            th2.Upload(busy.img);
            AaMotionInput still;
            const AaMotionInput* motion = nullptr;
            if (def.mode == AaMode::Temporal) {
                th2.UploadMotion(0, 0, false);
                still = th2.MotionInput(true, false);
                motion = &still;
            }
            th2.Run(150, motion);
            const AaStats st = th2.pass->Stats();
            TimingRow row;
            row.size = std::to_string(tw) + "x" + std::to_string(th);
            row.gpuMs = st.gpuMs;
            row.coverage = st.edgeCoverage;
            timing.push_back(row);
        }
    }

    printf("%-14s %10s %10s %8s %7s %8s %10s %8s %s\n", "scene", "before", "after", "ratio", "hpass",
           "maxdiff", "hud_chg%", "coverage", "check");
    for (const SceneResult& r : results) {
        printf("%-14s %10.3f %10.3f %8.3f %7.3f %8d %10.2f %7.1f%% %s\n", r.name.c_str(), r.before, r.after, r.ratio,
               r.energyRatio, r.maxDiff, r.hudChangedPct, static_cast<double>(r.coverage) * 100.0,
               r.ok ? "pass" : "FAIL");
    }
    printf("\nChecks: aliased edges (20-70 deg) reduce the largest step in a scanline by >= 20 %%; exact edges (0, 90 deg)\n"
           "change by < 2 %%; 4-px texture keeps >= 95 %% of its luma contrast and >= 90 %% of its high-pass energy;\n"
           "one-pixel lines keep >= 90 %% of their luma; text/HUD strokes keep >= 99 %% of their mean luma, change in\n"
           "<= 1 %% of their pixels and never move by > 64/255; gradient max change <= 4/255.\n");
    if (!timing.empty()) {
        printf("\nGPU filter time (%s, timestamp median, otherwise idle GPU):\n",
               def.mode == AaMode::Temporal ? "spatial, temporal resolve" : "spatial pass");
        for (const TimingRow& t : timing)
            printf("  %-10s %7.3f ms   (edge coverage %.1f %%)\n", t.size.c_str(), t.gpuMs,
                   static_cast<double>(t.coverage) * 100.0);
        printf("  Timing excludes motion estimation, statistics sampling, capture and presentation.\n");
    }
    printf("\n%s (%d failing check%s)\n", failures ? "FAILED" : "all checks passed", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}

int RunAaImage(const AaBenchOptions& o, const AdapterInfo& adapter) {
    std::string err;
    std::wstring werr;
    auto dev = GpuDevice::Create(&adapter.luid, werr);
    if (!dev) {
        printf("error: adapter '%s': %s\n", Narrow(adapter.name).c_str(), Narrow(werr).c_str());
        return 1;
    }
    int failures = 0;
    for (const fs::path& path : o.images) {
        Image src;
        if (!ReadPng(path.wstring(), src, err)) {
            printf("error: %s: %s\n", path.string().c_str(), err.c_str());
            ++failures;
            continue;
        }
        Harness h;
        if (!h.Init(*dev, src.w, src.h, DefaultSettings(o), err)) {
            printf("error: %s\n", err.c_str());
            ++failures;
            continue;
        }
        h.Upload(src);
        Image out;
        if (!h.Apply()) { printf("error: %s: Apply failed\n", path.string().c_str()); ++failures; continue; }
        if (!h.Read(out)) { printf("error: %s: readback failed\n", path.string().c_str()); ++failures; continue; }
        h.Run(120);
        const AaStats st = h.pass->Stats();
        const double before = HighPassEnergy(src);
        const double after = HighPassEnergy(out);
        const double ratio = before > 0.0 ? after / before : 1.0;
        const PixelChangeStats cs = PixelChange(src, out);
        const AaSettings def = DefaultSettings(o);
        printf("%s: %ux%u, %s strength %.2f, coverage %.1f %%, changed %.2f %% of pixels (mean |d| %.2f), "
               "high-pass energy %.2f -> %.2f (%.3f), max change %d, GPU %.3f ms\n",
               path.filename().string().c_str(), src.w, src.h,
               def.quality == AaQuality::Performance ? "Performance" : def.quality == AaQuality::Quality ? "Quality" : "Balanced",
               static_cast<double>(def.strength), static_cast<double>(st.edgeCoverage) * 100.0, cs.changedPct, cs.meanAbs,
               before, after, ratio, cs.maxDiff, st.gpuMs);
        if (o.saveImages && !o.outDir.empty()) {
            std::error_code ec;
            fs::create_directories(o.outDir, ec);
            const fs::path dst = o.outDir / (path.stem().string() + "_aa.png");
            if (WritePng(dst.wstring(), out, err)) printf("  wrote %s\n", dst.string().c_str());
            else printf("  warning: %s\n", err.c_str());
        }
    }
    return failures ? 1 : 0;
}

} // namespace bench
