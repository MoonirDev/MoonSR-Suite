#include "gpu_runner.h"
#include "imageops.h"
#include "present/screen_shader.h"

#include <array>
#include <cmath>
#include <cstring>
#include <fstream>

namespace bench {
namespace {

using namespace moonsr;
using Microsoft::WRL::ComPtr;

constexpr std::array kPresets{
    std::pair{ScreenShaderPreset::CrtMonitor, "crt-monitor"},
    std::pair{ScreenShaderPreset::CrtTv, "crt-tv"},
    std::pair{ScreenShaderPreset::HandheldLcd, "handheld-lcd"},
    std::pair{ScreenShaderPreset::DotMatrix, "game-boy-dot-matrix"},
    std::pair{ScreenShaderPreset::Scanlines, "scanlines"},
    std::pair{ScreenShaderPreset::PocketLcd, "game-boy-pocket"},
    std::pair{ScreenShaderPreset::Vibrance, "vibrance"},
    std::pair{ScreenShaderPreset::Vignette, "vignette"},
    std::pair{ScreenShaderPreset::AdaptiveSharpen, "adaptive-sharpen"},
};
struct Comparison {
    Size grid;
    FitMode fit;
    const char* prefix = "";
};
constexpr std::array kComparisons{
    Comparison{{160, 144}, FitMode::Fit},
    Comparison{{160, 144}, FitMode::Integer, "integer-"},
    Comparison{{240, 160}, FitMode::Fit},
    Comparison{{256, 224}, FitMode::Fit},
    Comparison{{640, 480}, FitMode::Fit},
};

Image Pattern(Size size) {
    constexpr uint8_t bands[][3] = {{192,192,192}, {35,205,210}, {210,185,30}, {48,194,48},
                                    {180,45,195}, {28,42,219}, {198,62,28}, {30,30,30}};
    Image result;
    result.Alloc(size.width, size.height);
    for (uint32_t y = 0; y < size.height; ++y) {
        for (uint32_t x = 0; x < size.width; ++x) {
            auto* p = result.Row(y) + x * 4;
            const uint32_t band = y * 4 / size.height;
            if (band == 1) {
                std::memcpy(p, bands[x * 8 / size.width], 3);
                continue;
            }
            int v = x * 255 / (size.width - 1);
            if (band == 2) v = ((x / 2 + y / 2) % 2) ? 192 : 72;
            if (band == 3) {
                // One-pixel diagonals and a small original tiled landscape.
                const int ridge = static_cast<int>((x / 8) % 10);
                const bool ground = y >= size.height - 5 - ridge;
                const bool line = (x + y) % 13 == 0;
                p[0] = ground ? 60 : line ? 244 : 208;
                p[1] = ground ? 165 : line ? 234 : 111;
                p[2] = ground ? 67 : line ? 244 : 48;
                continue;
            }
            p[0] = p[1] = p[2] = static_cast<uint8_t>(v);
        }
    }
    return result;
}

struct ScreenFixture {
    ScreenFixture(GpuRunner& gpu, ScreenShaderPass& shader) : gpu(gpu), shader(shader) {}

    GpuRunner& gpu;
    ScreenShaderPass& shader;
    Size output;
    Size grid;
    RectI dest;
    ComPtr<ID3D11Texture2D> input, scene, back, staging;
    ComPtr<ID3D11RenderTargetView> sceneRtv, backRtv;
    ID3D11ShaderResourceView* sceneSrv = nullptr;

    bool Init(Size targetSize) {
        output = targetSize;
        auto* device = gpu.Device().Device();
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = output.width;
        desc.Height = output.height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &scene)) ||
            FAILED(device->CreateRenderTargetView(scene.Get(), nullptr, &sceneRtv))) return false;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &back)) ||
            FAILED(device->CreateRenderTargetView(back.Get(), nullptr, &backRtv))) return false;
        desc.BindFlags = 0;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        sceneSrv = shader.ViewFor(scene.Get());
        return sceneSrv && SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging));
    }

    bool SetInput(const Image& image) {
        grid = {image.w, image.h};
        gpu.Pass().ResetSourceCache();
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = grid.width;
        desc.Height = grid.height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA source{image.px.data(), grid.width * 4, 0};
        return SUCCEEDED(gpu.Device().Device()->CreateTexture2D(&desc, &source, input.ReleaseAndGetAddressOf()));
    }

    bool Scale(bool retained, FitMode fit) {
        const RectI source{0, 0, static_cast<int>(grid.width), static_cast<int>(grid.height)};
        ScaleSettings settings;
        settings.scaler = ScalerKind::Nearest;
        settings.fit = fit;
        return gpu.Pass().Render(input.Get(), source, retained ? sceneRtv.Get() : backRtv.Get(), output, settings, &dest);
    }

    bool Apply(const ScreenShaderSettings& settings) {
        return shader.Draw(sceneSrv, backRtv.Get(), output, dest, grid, settings);
    }

    bool Read(Image& image) {
        auto* ctx = gpu.Device().Context();
        ctx->CopyResource(staging.Get(), back.Get());
        D3D11_MAPPED_SUBRESOURCE map{};
        if (FAILED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) return false;
        image.Alloc(output.width, output.height);
        for (uint32_t y = 0; y < output.height; ++y)
            std::memcpy(image.Row(y), static_cast<const uint8_t*>(map.pData) + size_t(y) * map.RowPitch, image.w * 4);
        ctx->Unmap(staging.Get(), 0);
        return true;
    }
};

bool CheckPhase(ScreenFixture& f) {
    Image flat, direct, retained, on, lowScale;
    flat.Alloc(16, 12);
    for (size_t i = 0; i < flat.px.size(); ++i) if (i % 4 != 3) flat.px[i] = 160;
    if (!f.SetInput(flat) || !f.Scale(false, FitMode::Integer) || !f.Read(direct) ||
        !f.Scale(true, FitMode::Integer)) return false;
    auto settings = ScreenShaderDefaults(ScreenShaderPreset::Scanlines);
    if (f.shader.Draw(nullptr, f.backRtv.Get(), f.output, f.dest, f.grid, settings)) return false;
    if (f.Apply(ScreenShaderDefaults(ScreenShaderPreset::Off))) return false;
    f.gpu.Device().Context()->CopyResource(f.back.Get(), f.scene.Get());
    if (!f.Read(retained) || direct.px != retained.px) return false;
    if (!f.Apply(settings) || !f.Read(on)) return false;
    const int x = f.dest.left + 12, top = f.dest.top;
    const auto value = [&](const Image& image, int y) { return image.Row(y)[x * 4]; };
    if (value(on, top + 2) < value(on, top) + 8 || value(on, top) != value(on, top + 6)) return false;
    settings.manualGrid = {79, 73};
    if (!f.Apply(settings) || !f.Read(lowScale) || lowScale.px != direct.px) return false;
    for (const auto preset : {ScreenShaderPreset::Vibrance, ScreenShaderPreset::Vignette,
                              ScreenShaderPreset::AdaptiveSharpen}) {
        auto effect = ScreenShaderDefaults(preset);
        effect.pattern = 0;
        if (!f.Apply(effect) || !f.Read(on) || on.px != direct.px) return false;
    }
    auto crt = ScreenShaderDefaults(ScreenShaderPreset::CrtMonitor);
    crt.pattern = crt.beam = crt.mask = 0;
    crt.brightness = 100;
    if (!f.Apply(crt) || !f.Read(retained) || retained.px != direct.px) return false;
    crt.curvature = 100;
    if (!f.Apply(crt) || !f.Read(on)) return false;
    const int centerY = (f.dest.top + f.dest.bottom) / 2;
    return on.Row(top)[f.dest.left * 4] == 0 &&
           retained.Row(top)[f.dest.left * 4] == 160 &&
           value(on, centerY) == value(retained, centerY) &&
           on.Row(top - 1)[f.dest.left * 4] == retained.Row(top - 1)[f.dest.left * 4];
}

bool BarsMatch(const Image& before, const Image& after, RectI dest) {
    for (uint32_t y = 0; y < before.h; ++y) {
        int left = static_cast<int>(before.w), right = left;
        if (static_cast<int>(y) >= dest.top && static_cast<int>(y) < dest.bottom) {
            left = dest.left;
            right = dest.right;
        }
        if (std::memcmp(before.Row(y), after.Row(y), size_t(left) * 4) ||
            std::memcmp(before.Row(y) + right * 4, after.Row(y) + right * 4, (before.w - right) * 4)) return false;
    }
    return true;
}

bool CheckStack(ScreenFixture& f) {
    auto curved = ScreenShaderDefaults(ScreenShaderPreset::CrtTv);
    curved.curvature = 80;
    auto vignette = ScreenShaderDefaults(ScreenShaderPreset::Vignette);
    vignette.pattern = 90;
    const ScreenShaderStack stack{vignette, curved, ScreenShaderDefaults(ScreenShaderPreset::Vibrance),
                                 ScreenShaderDefaults(ScreenShaderPreset::AdaptiveSharpen)};
    Image off, expected, actual, reversed;
    if (!f.SetInput(Pattern({16, 12})) || !f.Scale(false, FitMode::Integer) || !f.Read(off) ||
        !f.Scale(true, FitMode::Integer)) return false;
    for (const auto& effect : stack) {
        if (!f.Apply(effect)) return false;
        f.gpu.Device().Context()->CopyResource(f.scene.Get(), f.back.Get());
    }
    if (!f.Read(expected) || !f.Scale(true, FitMode::Integer)) return false;
    const auto applyStack = [&](const ScreenShaderStack& effects) {
        return f.shader.DrawStack(f.sceneSrv, f.backRtv.Get(), f.output, f.dest, f.grid, effects);
    };
    if (!applyStack(stack) || !f.Read(actual) || actual.px != expected.px || !BarsMatch(off, actual, f.dest))
        return false;
    const ScreenShaderStack swapped{curved, vignette, stack[2], stack[3]};
    return applyStack(swapped) && f.Read(reversed) && reversed.px != actual.px && BarsMatch(off, reversed, f.dest);
}

bool SaveComparison(const std::filesystem::path& file, const Image& image, RectI dest, std::string& error) {
    Image crop;
    crop.Alloc(240, 180);
    const int x = dest.left + dest.Width() / 3;
    const int y = dest.top + dest.Height() / 4 - 60;
    for (uint32_t row = 0; row < crop.h; ++row)
        std::memcpy(crop.Row(row), image.Row(y + row) + x * 4, crop.w * 4);
    auto cropPath = file;
    cropPath.replace_filename(file.stem().string() + "-crop.png");
    return WritePng(file.wstring(), image, error) && WritePng(cropPath.wstring(), crop, error);
}

std::array<double, 2> Quantiles(std::vector<double>& samples) {
    std::sort(samples.begin(), samples.end());
    return {samples[samples.size() / 2], samples[static_cast<size_t>(std::ceil(samples.size() * 0.95)) - 1]};
}

bool Measure(ScreenFixture& f, ScreenShaderPreset preset, uint32_t warmup, uint32_t count,
             std::array<std::array<double, 2>, 4>& result) {
    auto* device = f.gpu.Device().Device();
    auto* ctx = f.gpu.Device().Context();
    const auto settings = ScreenShaderDefaults(preset);
    for (uint32_t i = 0; i < warmup; ++i)
        if (!f.Scale(false, FitMode::Stretch) || !f.Scale(true, FitMode::Stretch) || !f.Apply(settings)) return false;

    constexpr size_t kBatch = 24;
    std::array<std::array<ComPtr<ID3D11Query>, 5>, kBatch> queries;
    const D3D11_QUERY_DESC timestamp{D3D11_QUERY_TIMESTAMP, 0};
    for (auto& pair : queries)
        for (auto& q : pair)
            if (FAILED(device->CreateQuery(&timestamp, &q))) return false;
    const D3D11_QUERY_DESC scope{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
    ComPtr<ID3D11Query> disjoint;
    if (FAILED(device->CreateQuery(&scope, &disjoint))) return false;
    std::array<std::vector<double>, 4> values;
    size_t discarded = 0;
    while (values[0].size() < count && discarded < 8) {
        const size_t n = std::min(kBatch, count - values[0].size());
        ctx->Begin(disjoint.Get());
        for (size_t i = 0; i < n; ++i) {
            const auto& q = queries[i];
            const auto off = [&]() {
                ctx->End(q[0].Get());
                const bool ok = f.Scale(false, FitMode::Stretch);
                ctx->End(q[1].Get());
                return ok;
            };
            const auto on = [&]() {
                ctx->End(q[2].Get());
                if (!f.Scale(true, FitMode::Stretch)) return false;
                ctx->End(q[3].Get());
                if (!f.Apply(settings)) return false;
                ctx->End(q[4].Get());
                return true;
            };
            if (!(i % 2 == 0 ? (off() && on()) : (on() && off()))) return false;
        }
        ctx->End(disjoint.Get());
        ctx->Flush();
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT data{};
        if (!WaitGpuQuery(ctx, disjoint.Get(), &data, sizeof(data))) return false;
        if (data.Disjoint || !data.Frequency) { ++discarded; continue; }
        for (size_t i = 0; i < n; ++i) {
            std::array<UINT64, 5> time{};
            for (size_t j = 0; j < time.size(); ++j)
                if (!WaitGpuQuery(ctx, queries[i][j].Get(), &time[j], sizeof(time[j]))) return false;
            if (time[0] > time[1] || time[2] > time[3] || time[3] > time[4]) return false;
            const double multiplier = 1000.0 / static_cast<double>(data.Frequency);
            const double off = (time[1] - time[0]) * multiplier;
            const double on = (time[4] - time[2]) * multiplier;
            values[0].push_back(off);
            values[1].push_back(on);
            values[2].push_back((time[4] - time[3]) * multiplier);
            values[3].push_back(on - off);
        }
    }
    if (values[0].size() != count || !count) return false;
    for (size_t i = 0; i < result.size(); ++i) result[i] = Quantiles(values[i]);
    return true;
}

} // namespace

bool GpuRunner::CheckScreenShaders(const std::filesystem::path& directory, uint32_t warmup,
                                  uint32_t samples, std::string& err) {
    std::wstring createError;
    auto shader = ScreenShaderPass::Create(Device(), createError);
    if (!shader) { err = Narrow(createError); return false; }
    ScreenFixture fixture{*this, *shader};
    if (!fixture.Init({96, 80}) || !CheckPhase(fixture)) {
        err = "screen shader phase, Off, fallback, undersampling or curvature check failed";
        return false;
    }
    printf("Screen shaders: phase, Off parity, invalid-input fallback, undersampling and curvature checks passed\n");
    if (!CheckStack(fixture)) { err = "screen shader stack composition or order check failed"; return false; }
    printf("Screen shaders: ordered multi-pass output matches individual passes and preserves letterbox bars\n");
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    if (ec) { err = ec.message(); return false; }
    std::ofstream csv(directory / "gpu-timings.csv");
    csv << "adapter,driver,preset,width,height,grid_width,grid_height,samples,off_median_ms,off_p95_ms,"
           "on_median_ms,on_p95_ms,draw_median_ms,draw_p95_ms,delta_median_ms,delta_p95_ms\n";
    if (!csv) { err = "could not open the shader timing report"; return false; }

    for (Size output : {Size{1920,1080}, Size{2560,1440}, Size{3840,2160}}) {
        ScreenFixture f{*this, *shader};
        if (!f.Init(output)) { err = "could not create screen shader targets"; return false; }
        for (const auto& [grid, fit, prefix] : kComparisons) {
            if (!f.SetInput(Pattern(grid))) { err = "could not upload the emulation fixture"; return false; }
            const auto base = std::to_string(output.height) + "p-" + std::to_string(grid.width) + "x" +
                              std::to_string(grid.height) + "-" + prefix;
            Image off, on;
            if (!f.Scale(false, fit) || !f.Read(off) || !f.Scale(true, fit)) {
                err = "could not render the Off reference";
                return false;
            }
            if (!SaveComparison(directory / (base + "off.png"), off, f.dest, err)) return false;
            std::vector<uint64_t> looks;
            for (const auto& [preset, name] : kPresets) {
                if (!f.Apply(ScreenShaderDefaults(preset)) || !f.Read(on) || !BarsMatch(off, on, f.dest) || on.px == off.px) {
                    err = std::string(name) + " failed the image or untouched-bars check";
                    return false;
                }
                const uint64_t hash = Fnv1a(on.px.data(), on.px.size());
                if (std::find(looks.begin(), looks.end(), hash) != looks.end()) {
                    err = std::string(name) + " produced a duplicate look";
                    return false;
                }
                looks.push_back(hash);
                if (!SaveComparison(directory / (base + name + ".png"), on, f.dest, err)) return false;
            }
            auto curved = ScreenShaderDefaults(ScreenShaderPreset::CrtTv);
            curved.curvature = 70;
            if (!f.Apply(curved) || !f.Read(on) || !BarsMatch(off, on, f.dest)) {
                err = "curved CRT failed the image or untouched-bars check";
                return false;
            }
            if (!SaveComparison(directory / (base + "crt-tv-curved.png"), on, f.dest, err)) return false;
        }
        constexpr Size timingGrid{320, 240};
        if (!f.SetInput(Pattern(timingGrid))) { err = "could not upload the timing fixture"; return false; }
        for (const auto& [preset, name] : kPresets) {
            std::array<std::array<double, 2>, 4> result{};
            if (!Measure(f, preset, warmup, samples, result)) { err = std::string("timing failed for ") + name; return false; }
            csv << Narrow(Info().name) << ',' << DriverVersionString(Info().driverVersion) << ',' << name << ','
                << output.width << ',' << output.height << ',' << timingGrid.width << ',' << timingGrid.height << ',' << samples;
            for (const auto& q : result) csv << ',' << q[0] << ',' << q[1];
            csv << '\n';
            printf("%u x %u %-19s draw p95 %7.4f ms, paired delta p95 %7.4f ms\n",
                   output.width, output.height, name, result[2][1], result[3][1]);
        }
    }
    csv.flush();
    if (!csv) { err = "could not finish writing the shader timing report"; return false; }
    return true;
}

} // namespace bench
