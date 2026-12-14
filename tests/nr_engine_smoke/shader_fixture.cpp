// GPU readback and timestamp checks for the built-in MoonNR runtime.
#include "gpu/gpu_device.h"
#include "neural/neural_bridge.h"

#include <DirectXPackedVector.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {
using namespace moonsr;
using Microsoft::WRL::ComPtr;
using DirectX::PackedVector::XMConvertFloatToHalf;
using DirectX::PackedVector::XMConvertHalfToFloat;

struct Pixel {
    uint8_t blue, green, red, alpha;
    bool operator==(const Pixel&) const = default;
};

std::vector<Pixel> Frame(Size size, int shift) {
    std::vector<Pixel> pixels(static_cast<size_t>(size.width) * size.height);
    for (uint32_t y = 0; y < size.height; ++y) {
        for (uint32_t x = 0; x < size.width; ++x) {
            const float u = static_cast<float>(static_cast<int>(x) - shift);
            const auto v = static_cast<uint8_t>(100 + 18 * std::sin(.34f * u + .13f * y) +
                                               9 * std::sin(1.6f * u + .5f * y));
            pixels[static_cast<size_t>(y) * size.width + x] = {v, v, v, static_cast<uint8_t>((x + 3 * y) % 253)};
        }
    }
    return pixels;
}

template<typename T>
ComPtr<ID3D11Texture2D> Upload(GpuDevice& gpu, Size size, DXGI_FORMAT format, const std::vector<T>& pixels) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = size.width;
    desc.Height = size.height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = format;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data{pixels.data(), size.width * static_cast<uint32_t>(sizeof(T)), 0};
    ComPtr<ID3D11Texture2D> texture;
    gpu.Device()->CreateTexture2D(&desc, &data, &texture);
    return texture;
}

template<typename T>
std::vector<T> Readback(GpuDevice& gpu, ID3D11Texture2D* texture) {
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(gpu.Device()->CreateTexture2D(&desc, nullptr, &staging))) return {};
    gpu.Context()->CopyResource(staging.Get(), texture);
    D3D11_MAPPED_SUBRESOURCE map{};
    if (FAILED(gpu.Context()->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) return {};
    std::vector<T> pixels(static_cast<size_t>(desc.Width) * desc.Height);
    for (uint32_t y = 0; y < desc.Height; ++y)
        std::memcpy(pixels.data() + static_cast<size_t>(y) * desc.Width,
                    static_cast<const uint8_t*>(map.pData) + static_cast<size_t>(y) * map.RowPitch,
                    desc.Width * sizeof(T));
    gpu.Context()->Unmap(staging.Get(), 0);
    return pixels;
}

bool CheckSdr(GpuDevice& gpu, NeuralBridge& nr, NeuralSettings settings, std::wstring& error) {
    constexpr Size size{99, 69};
    constexpr RectI crop{5, 3, 94, 64};
    auto pixels = Frame(size, 0);
    for (uint32_t y = 5; y <= 13; ++y) {
        for (uint32_t x = 8; x <= 50; ++x) {
            const uint8_t v = x % 3 ? 255 : 0;
            pixels[static_cast<size_t>(y) * size.width + x] = {v, v, v, 255};
        }
    }
    const auto input = Upload(gpu, size, DXGI_FORMAT_B8G8R8A8_UNORM, pixels);
    const auto moved = Upload(gpu, size, DXGI_FORMAT_B8G8R8A8_UNORM, Frame(size, 3));
    ID3D11Texture2D* output = nullptr;
    RectI rect;
    const auto process = [&](ID3D11Texture2D* source, uint64_t frame, bool reset, const PictureSettings& picture = {}) {
        return nr.Process(source, crop, 0, frame, reset, picture, output, rect, error) &&
               rect == RectI{0, 0, crop.Width(), crop.Height()};
    };
    settings.shaderPreset = 1;
    if (!nr.UpdateSettings(settings, error) || !process(input.Get(), 1, true)) return false;
    const auto first = Readback<Pixel>(gpu, output);
    if (first.size() != static_cast<size_t>(crop.Width()) * crop.Height()) return false;
    int changed = 0;
    for (int y = crop.top; y < crop.bottom; ++y) {
        for (int x = crop.left; x < crop.right; ++x) {
            const auto actual = first[static_cast<size_t>(y - crop.top) * crop.Width() + x - crop.left];
            const auto source = pixels[static_cast<size_t>(y) * size.width + x];
            const int delta = std::abs(actual.red - source.red);
            if (actual.alpha != source.alpha || delta > 20) {
                error = L"Alpha changed or correction exceeded 20 levels";
                return false;
            }
            if (y >= 6 && y <= 12 && x >= 9 && x <= 49 && actual != source) return false;
            changed += delta > 0;
        }
    }
    if (changed < 300) {
        error = L"Only " + std::to_wstring(changed) + L" pixels refined";
        return false;
    }
    if (!process(moved.Get(), 2, false)) return false;
    // The moving material region translates in whole pixels. Compare without the crop or overlay border.
    const auto measureMotion = [&](const std::vector<Pixel>& before, const std::vector<Pixel>& after) {
        if (before.size() != first.size() || after.size() != first.size()) return 255;
        int peak = 0;
        for (int y = 20; y < 55; ++y) {
            for (int x = 12; x < 85; ++x) {
                const size_t index = static_cast<size_t>(y - crop.top) * crop.Width() + x - crop.left;
                peak = std::max(peak, std::abs(after[index].red - before[index - 3].red));
            }
        }
        return peak;
    };
    const int motionDelta = measureMotion(first, Readback<Pixel>(gpu, output));
    if (motionDelta > 1) {
        error = L"Aligned Native motion delta " + std::to_wstring(motionDelta);
        return false;
    }
    if (!process(input.Get(), 3, false) || Readback<Pixel>(gpu, output) != first ||
        !process(input.Get(), 90, true) || Readback<Pixel>(gpu, output) != first) return false;
    // A multi-pass call must match serial one-pass invocations, including crop rebasing.
    // Apply exposure on the last pass only. Compare even and odd target swaps and the maximum.
    PictureSettings exposure;
    exposure.enabled = true;
    exposure.exposure = 50;
    for (const uint32_t count : {2u, 3u, 20u}) {
        settings.passes = 1;
        if (!nr.UpdateSettings(settings, error) || !process(input.Get(), 1, true)) return false;
        for (uint32_t i = 1; i < count; ++i) {
            auto* previous = output;
            const RectI full = rect;
            if (!nr.Process(previous, full, 0, i + 1, false, i + 1 == count ? exposure : PictureSettings{},
                            output, rect, error)) return false;
        }
        const auto serial = Readback<Pixel>(gpu, output);
        settings.passes = count;
        if (!nr.UpdateSettings(settings, error) || !process(input.Get(), 1, true, exposure) ||
            serial.empty() || Readback<Pixel>(gpu, output) != serial) {
            error = L"MoonNR multipass mismatch at " + std::to_wstring(count);
            return false;
        }
    }
    settings.passes = 1;
    wprintf(L"  Multipass: 2, 3 and 20 passes match serial output with final-only exposure\n");
    settings.shaderPreset = 0;
    if (!nr.UpdateSettings(settings, error) || !process(input.Get(), 91, false)) return false;
    const auto balanced = Readback<Pixel>(gpu, output);
    if (!process(moved.Get(), 92, false)) return false;
    const int balancedMotion = measureMotion(balanced, Readback<Pixel>(gpu, output));
    if (balancedMotion > 4) {
        error = L"Aligned Balanced motion delta " + std::to_wstring(balancedMotion);
        return false;
    }
    wprintf(L"  SDR crop, overlay, motion and scene cut: %d pixels refined, aligned motion delta %d Quality / %d Balanced levels\n",
            changed, motionDelta, balancedMotion);

    settings.intensityPercent = 0;
    if (!nr.UpdateSettings(settings, error) ||
        !nr.Process(input.Get(), crop, 0, 93, false, {}, output, rect, error) ||
        output != input.Get() || rect != crop) return false;
    PictureSettings picture;
    picture.enabled = true;
    picture.exposure = 100;
    if (!process(input.Get(), 94, false, picture)) return false;
    const auto adjusted = Readback<Pixel>(gpu, output);
    const size_t probe = static_cast<size_t>(crop.Width()) * 35 + 10;
    const Pixel before = pixels[static_cast<size_t>(crop.top + 35) * size.width + crop.left + 10];
    return adjusted.size() == first.size() && adjusted[probe].red > before.red && adjusted[probe].alpha == before.alpha;
}

bool CheckHdr(GpuDevice& gpu, NeuralBridge& nr, const NeuralSettings& settings, std::wstring& error) {
    struct HalfPixel { uint16_t r, g, b, a; };
    constexpr Size size{63, 49};
    std::vector<HalfPixel> pixels(static_cast<size_t>(size.width) * size.height);
    for (uint32_t y = 0; y < size.height; ++y) {
        for (uint32_t x = 0; x < size.width; ++x) {
            const float variation = .22f * std::sin(.47f * x + .28f * y) + .1f * std::sin(1.5f * x);
            pixels[static_cast<size_t>(y) * size.width + x] = {XMConvertFloatToHalf(3 + variation),
                XMConvertFloatToHalf(1.4f + variation), XMConvertFloatToHalf(-.12f), XMConvertFloatToHalf(.8f)};
        }
    }
    const auto input = Upload(gpu, size, DXGI_FORMAT_R16G16B16A16_FLOAT, pixels);
    ID3D11Texture2D* output = nullptr;
    RectI rect;
    if (!nr.UpdateSettings(settings, error) ||
        !nr.Process(input.Get(), {0, 0, size.width, size.height}, 0, 1, true, {}, output, rect, error)) return false;
    D3D11_TEXTURE2D_DESC desc{};
    output->GetDesc(&desc);
    if (desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT) return false;
    const auto actual = Readback<HalfPixel>(gpu, output);
    if (actual.size() != pixels.size()) return false;
    bool changed = false;
    for (size_t i = 0; i < pixels.size(); ++i) {
        if (!(XMConvertHalfToFloat(actual[i].r) > 1 && XMConvertHalfToFloat(actual[i].b) < 0) ||
            actual[i].a != pixels[i].a) return false;
        changed |= actual[i].r != pixels[i].r;
    }
    wprintf(L"  HDR scRGB: highlights, signed gamut and alpha preserved\n");
    return changed;
}

template<typename T>
bool Query(GpuDevice& gpu, ID3D11Query* query, T& value) {
    const ULONGLONG deadline = GetTickCount64() + 10000;
    HRESULT hr;
    while ((hr = gpu.Context()->GetData(query, &value, sizeof(value), D3D11_ASYNC_GETDATA_DONOTFLUSH)) == S_FALSE &&
           GetTickCount64() < deadline) Sleep(1);
    return hr == S_OK;
}

bool TimeShaders(GpuDevice& gpu, NeuralBridge& nr, NeuralSettings settings, std::wstring& error) {
    ComPtr<ID3D11Query> disjoint, start, end;
    D3D11_QUERY_DESC query{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
    if (FAILED(gpu.Device()->CreateQuery(&query, &disjoint))) return false;
    query.Query = D3D11_QUERY_TIMESTAMP;
    if (FAILED(gpu.Device()->CreateQuery(&query, &start)) || FAILED(gpu.Device()->CreateQuery(&query, &end))) return false;
    constexpr int samples = 24;
    for (const Size size : {Size{1920, 1080}, Size{3840, 2160}}) {
        const auto input = Upload(gpu, size, DXGI_FORMAT_B8G8R8A8_UNORM, Frame(size, 0));
        const RectI crop{0, 0, static_cast<int32_t>(size.width), static_cast<int32_t>(size.height)};
        ID3D11Texture2D* output = nullptr;
        RectI rect;
        for (uint32_t preset : {1u, 0u, 2u}) {
            settings.shaderPreset = preset;
            if (!nr.UpdateSettings(settings, error)) return false;
            for (int frame = 0; frame < 8; ++frame) {
                if (!nr.Process(input.Get(), crop, 0, frame, false, {}, output, rect, error)) return false;
            }
            double timings[5]{};
            for (double& duration : timings) {
                gpu.Context()->Begin(disjoint.Get());
                gpu.Context()->End(start.Get());
                for (int frame = 0; frame < samples; ++frame) {
                    if (!nr.Process(input.Get(), crop, 0, frame + 8, false, {}, output, rect, error)) return false;
                }
                gpu.Context()->End(end.Get());
                gpu.Context()->End(disjoint.Get());
                gpu.Context()->Flush();
                D3D11_QUERY_DATA_TIMESTAMP_DISJOINT frequency{};
                uint64_t begin = 0, finish = 0;
                if (!Query(gpu, disjoint.Get(), frequency) || frequency.Disjoint || !frequency.Frequency ||
                    !Query(gpu, start.Get(), begin) || !Query(gpu, end.Get(), finish) || finish <= begin) return false;
                duration = 1000.0 * (finish - begin) / frequency.Frequency / samples;
            }
            std::sort(std::begin(timings), std::end(timings));
            wprintf(L"  %ux%u %ls: %.3f ms/frame GPU median (range %.3f to %.3f, five batches of %d)\n",
                    size.width, size.height,
                    preset == 1 ? L"Quality" : preset == 2 ? L"Performance" : L"Balanced",
                    timings[2], timings[0], timings[4], samples);
        }
    }
    return true;
}
} // namespace

int RunShaderFixture() {
    wchar_t filter[256]{};
    GetEnvironmentVariableW(L"MOONSR_NR_SMOKE_ADAPTER", filter, ARRAYSIZE(filter));
    const auto adapters = GpuDevice::EnumerateAdapters();
    const auto adapter = std::find_if(adapters.begin(), adapters.end(), [&](const AdapterInfo& info) {
        return info.supportsCompute && (!info.isSoftware || *filter) && info.name.find(filter) != std::wstring::npos;
    });
    if (adapter == adapters.end()) {
        fwprintf(stderr, L"No Direct3D 11 adapter matched '%ls'.\n", filter);
        return 1;
    }
    std::wstring error;
    NeuralSettings settings;
    settings.runtime = NeuralRuntime::Shader;
    auto gpu = GpuDevice::Create(&adapter->luid, error);
    auto nr = gpu ? NeuralBridge::CreateShader(*gpu, settings, error) : nullptr;
    wprintf(L"MoonNR fixture on %ls\n", adapter->name.c_str());
    if (!nr || !CheckSdr(*gpu, *nr, settings, error) || !CheckHdr(*gpu, *nr, settings, error) ||
        (!adapter->isSoftware && !TimeShaders(*gpu, *nr, settings, error))) {
        fwprintf(stderr, L"MoonNR GPU fixture failed. %ls\n", error.c_str());
        return 1;
    }
    return 0;
}
