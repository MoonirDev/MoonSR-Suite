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

bool CheckMaterials(GpuDevice& gpu, NeuralBridge& nr, NeuralSettings settings, std::wstring& error) {
    // Horizontal bands of uniform paint, warm and neutral ramps and a soft reflection.
    constexpr Size size{160, 96};
    constexpr RectI area{0, 0, 160, 96};
    std::vector<Pixel> pixels(size.width * size.height);
    for (uint32_t y = 0; y < size.height; ++y) {
        for (uint32_t x = 0; x < size.width; ++x) {
            const auto ramp = static_cast<uint8_t>(65 + x / 2);
            const float d = (static_cast<int>(x) - 80) / 14.f;
            const auto gloss = static_cast<uint8_t>(90 + 164 * std::exp(-d * d));
            Pixel color{123, 123, 123, 127};
            if (y >= 72) color = {gloss, gloss, gloss, 127};
            else if (y >= 48) color = {ramp, ramp, ramp, 127};
            else if (y >= 24) color = {ramp, static_cast<uint8_t>(ramp + 6), static_cast<uint8_t>(ramp + 26), 127};
            pixels[y * size.width + x] = color;
        }
    }
    auto source = Upload(gpu, size, DXGI_FORMAT_B8G8R8A8_UNORM, pixels);
    for (uint32_t preset : {0u, 1u, 2u}) {
        settings.shaderPreset = preset;
        ID3D11Texture2D* output = nullptr;
        RectI rect{};
        if (!source || !nr.UpdateSettings(settings, error) ||
            !nr.Process(source.Get(), area, 0, 1, true, {}, output, rect, error)) return false;
        const auto result = Readback<Pixel>(gpu, output);
        if (result.size() != pixels.size() || rect != area) return false;
        int warm = 0, neutral = 0;
        for (uint32_t x = 12; x < size.width - 12; ++x) {
            const auto probe = [&, x](uint32_t y) { return result[y * size.width + x]; };
            warm += probe(36).green - pixels[36 * size.width + x].green;
            neutral += probe(60).green - pixels[60 * size.width + x].green;
            const Pixel reflection = probe(84);
            if (probe(12) != pixels[12 * size.width + x] || reflection.alpha != 127 ||
                reflection.red == 255 || reflection.red != reflection.blue || reflection.red != reflection.green ||
                std::abs(probe(36).green - result[36 * size.width + x - 1].green) > 3) {
                error = L"MoonNR introduced banding, clipping, a tint or a flat-field change";
                return false;
            }
        }
        if (warm >= neutral || result[84 * size.width + 80].red <= result[84 * size.width + 70].red) {
            error = L"MoonNR lost the warm midtone response or reflection shape";
            return false;
        }
    }
    wprintf(L"  Warm and neutral gradients, flat paint and reflection peak passed at all presets\n");
    return true;
}

bool CheckFaceToggle(GpuDevice& gpu, NeuralBridge& nr, NeuralSettings settings, std::wstring& error) {
    constexpr Size size{197, 131};
    constexpr RectI crop{3, 5, 194, 126};
    auto pixels = Frame(size, 0);
    for (int y = crop.top; y < crop.bottom; ++y) {
        for (int x = crop.left; x < crop.right; ++x) {
            const float u = (x - 94) / 43.f, v = (y - 65) / 56.f;
            if (u * u + v * v > 1) continue;
            const float eye = std::exp(-60 * (std::abs(u) - .4f) * (std::abs(u) - .4f) - 140 * (v + .14f) * (v + .14f));
            const auto t = static_cast<uint8_t>(114 - 37 * u - 12 * v - 51 * eye);
            pixels[y * size.width + x] = {t, static_cast<uint8_t>(t + 10), static_cast<uint8_t>(t + 32), 190};
        }
    }
    auto input = Upload(gpu, size, DXGI_FORMAT_B8G8R8A8_UNORM, pixels);
    if (!input) return false;
    for (uint32_t passes : {1u, 2u, 3u}) {
        settings.passes = passes;
        std::vector<Pixel> first;
        for (bool enable : {true, false, true}) {
            settings.enhanceFaces = enable;
            ID3D11Texture2D* output = nullptr;
            RectI rect;
            if (!nr.UpdateSettings(settings, error) ||
                !nr.Process(input.Get(), crop, 0, passes, false, {}, output, rect, error)) return false;
            auto result = Readback<Pixel>(gpu, output);
            if (result.size() != static_cast<size_t>(crop.Width() * crop.Height())) return false;
            if (enable) {
                if (!first.empty() && first != result) {
                    error = L"Face protection persisted after enabling face enhancement";
                    return false;
                }
                first = std::move(result);
                continue;
            }
            size_t protectedPixels = 0, backgroundChanges = 0;
            for (int y = crop.top; y < crop.bottom; ++y) {
                for (int x = crop.left; x < crop.right; ++x) {
                    const auto& raw = pixels[y * size.width + x];
                    const size_t i = (y - crop.top) * crop.Width() + x - crop.left;
                    if (raw.alpha != result[i].alpha) return false;
                    if (raw.alpha == 190 && first[i] != raw && result[i] == raw) ++protectedPixels;
                    if (x < 30 && result[i] != raw) ++backgroundChanges;
                }
            }
            if (protectedPixels < 500 || backgroundChanges < 200) {
                error = L"Face protection missed the portrait or disabled the background";
                return false;
            }
        }
    }
    wprintf(L"  Live face protection, background and alpha passed for 1, 2 and 3 passes\n");
    return true;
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

bool CheckGameplayLighting(GpuDevice& gpu, NeuralBridge& nr, NeuralSettings settings, std::wstring& error) {
    // Give both surfaces the same texture. Their lighting should move in
    // opposite directions, even when a bright overlay crosses the image.
    constexpr Size size{385, 217};
    constexpr RectI crop{3, 4, 382, 213};
    std::vector<Pixel> pixels(size.width * size.height);
    for (uint32_t y = 0; y < size.height; ++y) {
        for (uint32_t x = 0; x < size.width; ++x) {
            const int d = static_cast<int>(9 * std::sin(.52f * x + .19f * y) + 4 * std::cos(.71f * y));
            const auto v = static_cast<uint8_t>(48 + d);
            Pixel p{v, v, v, 137};
            if (x >= 192) p = {static_cast<uint8_t>(43 + d), static_cast<uint8_t>(83 + d),
                               static_cast<uint8_t>(111 + d), 137};
            if (y < 54) p = {229, 229, 229, 137};
            if (y == 107) p = {255, 255, 255, 137};
            pixels[y * size.width + x] = p;
        }
    }
    auto input = Upload(gpu, size, DXGI_FORMAT_B8G8R8A8_UNORM, pixels);
    settings.moonModel = 2;
    settings.shaderPreset = 0;
    settings.enhanceFaces = true;
    settings.neuralTextureUpscaling = false;
    int previousFill = 0, previousWarm = 0;
    for (uint32_t count : {1u, 2u}) {
        settings.passes = count;
        ID3D11Texture2D* output = nullptr;
        RectI rect{};
        if (!input || !nr.UpdateSettings(settings, error) ||
            !nr.Process(input.Get(), crop, 0, 1, true, {}, output, rect, error)) return false;
        const auto result = Readback<Pixel>(gpu, output);
        if (rect != RectI{0, 0, crop.Width(), crop.Height()} ||
            result.size() != static_cast<size_t>(crop.Width()) * crop.Height()) return false;
        int fill = 0, warm = 0;
        for (int y = crop.top; y < crop.bottom; ++y) {
            for (int x = crop.left; x < crop.right; ++x) {
                const auto p = pixels[y * size.width + x];
                const auto q = result[(y - crop.top) * crop.Width() + x - crop.left];
                if (p.alpha != q.alpha || ((y == 107 || y < 24) && p != q)) {
                    error = L"V2 lighting changed the flat background, overlay or alpha";
                    return false;
                }
                if (y < 132 || y >= 196) continue;
                if (x >= 32 && x < 160) fill += q.green - p.green;
                if (x >= 224 && x < 352) warm += q.green - p.green;
            }
        }
        constexpr int samples = 128 * 64;
        if (fill < previousFill + samples / 2 || warm > previousWarm - samples / 2) {
            error = L"V2 lighting lost shade fill, warm material contrast or the second pass";
            return false;
        }
        previousFill = fill;
        previousWarm = warm;
        wprintf(L"  V2 lighting x%u, shade %+.2f and warm %+.2f levels\n",
                count, double(fill) / samples, double(warm) / samples);
    }
    return true;
}

bool CheckSharedCast(GpuDevice& gpu, NeuralBridge& nr, NeuralSettings settings, std::wstring& error) {
    // The same ridged surface can be warm metal in neutral light or a
    // diffuse surface under an illuminant shared with its surroundings.
    constexpr Size size{960, 540};
    constexpr RectI crop{0, 0, 960, 540};
    settings.moonModel = 2;
    settings.shaderPreset = 0;
    settings.enhanceFaces = true;
    settings.neuralTextureUpscaling = false;
    std::vector<Pixel> pixels(size.width * size.height);
    for (uint32_t count : {1u, 2u}) {
        settings.passes = count;
        double shift[2]{};
        for (int lit = 0; lit < 2; ++lit) {
            for (int y = 0; y < crop.bottom; ++y) {
                for (int x = 0; x < crop.right; ++x) {
                    const int d = static_cast<int>(8 * std::sin(.19f * x + .31f * y) + 4 * std::cos(.24f * y));
                    auto v = [d](int base) { return static_cast<uint8_t>(base + d); };
                    const bool center = x >= 416 && x < 544 && y >= 206 && y < 334;
                    Pixel surface = lit ? Pixel{v(53), v(124), v(131), 129} : Pixel{v(120), v(120), v(120), 129};
                    if (center) surface = Pixel{v(43), v(115), v(137), 129};
                    pixels[y * size.width + x] = surface;
                }
            }
            auto input = Upload(gpu, size, DXGI_FORMAT_B8G8R8A8_UNORM, pixels);
            ID3D11Texture2D* output = nullptr;
            RectI rect{};
            if (!input || !nr.UpdateSettings(settings, error) ||
                !nr.Process(input.Get(), crop, 0, 1, true, {}, output, rect, error)) return false;
            const auto result = Readback<Pixel>(gpu, output);
            if (result.size() != pixels.size() || rect != crop) return false;
            for (int y = 238; y < 302; ++y) {
                for (int x = 448; x < 512; ++x) {
                    const auto i = y * size.width + x;
                    if (result[i].alpha != pixels[i].alpha) return false;
                    shift[lit] += (result[i].green - pixels[i].green) / 4096.;
                }
            }
        }
        wprintf(L"  V2 shared cast x%u, isolated %+.2f and diffuse %+.2f levels\n", count, shift[0], shift[1]);
        if (shift[0] >= -1 || shift[1] < shift[0] + 1 || std::abs(shift[1]) > 4) {
            error = L"V2 confused diffuse illumination with isolated warm metal";
            return false;
        }
    }
    return true;
}

bool CheckMovingGloss(GpuDevice& gpu, NeuralBridge& nr, NeuralSettings settings, std::wstring& error) {
    // A moving broad reflection on neutral material should recover energy
    // at its peak without leaving a trail on the dark, uniform receiver.
    constexpr Size size{960, 540};
    constexpr RectI crop{0, 0, 960, 540};
    settings.moonModel = 2;
    settings.shaderPreset = 0;
    settings.enhanceFaces = true;
    std::vector<Pixel> pixels(size.width * size.height);
    for (uint32_t count : {1u, 2u}) {
        settings.passes = count;
        for (bool texture : {false, true}) {
            settings.neuralTextureUpscaling = texture;
            if (!nr.UpdateSettings(settings, error)) return false;
            double previous = 0;
            for (int frame = 0; frame < 3; ++frame) {
                const int center = 324 + 68 * frame;
                for (int y = 0; y < 540; ++y) {
                    for (int x = 0; x < 960; ++x) {
                        const float dx = (x - center) / 10.f, dy = (y - 270) / 15.f;
                        const float spot = 112 * std::exp(-.5f * (dx * dx + dy * dy));
                        const auto v = static_cast<uint8_t>(63.5f + spot);
                        pixels[y * 960 + x] = {v, v, v, 155};
                    }
                }
                auto input = Upload(gpu, size, DXGI_FORMAT_B8G8R8A8_UNORM, pixels);
                ID3D11Texture2D* output = nullptr;
                RectI rect{};
                if (!input || !nr.Process(input.Get(), crop, 0, frame + 1, frame == 0, {}, output, rect, error))
                    return false;
                const auto result = Readback<Pixel>(gpu, output);
                if (rect != crop || result.size() != pixels.size()) return false;
                double peak = 0;
                int samples = 0, maxTail = 0;
                for (int y = 260; y < 281; ++y) {
                    for (int x = 215; x < 540; ++x) {
                        const int dx = std::abs(x - center);
                        const auto p = pixels[y * 960 + x], q = result[y * 960 + x];
                        if (p.alpha != q.alpha) return false;
                        const int delta = int(q.green) - p.green;
                        if (dx > 56) maxTail = std::max(maxTail, std::abs(delta));
                        if (dx <= 4 && std::abs(y - 270) <= 6) {
                            peak += delta;
                            ++samples;
                        }
                    }
                }
                peak /= samples;
                wprintf(L"  V2 moving reflection x%u, texture %d, core %+.2f, tail %d\n", count, texture, peak, maxTail);
                if (peak < 1 || peak > 42 || maxTail > 2 || (frame && std::abs(peak - previous) > 3)) {
                    error = L"V2 moving reflection lost its peak, flickered or leaked into flat paint";
                    return false;
                }
                previous = peak;
            }
        }
    }
    return true;
}

bool CheckStripLight(GpuDevice& gpu, NeuralBridge& nr, NeuralSettings settings, std::wstring& error) {
    // The blue channel is already saturated. The light can still brighten
    // in red and green while its surrounding glow becomes less washed out.
    constexpr Size size{640, 360};
    constexpr RectI crop{0, 0, 640, 360};
    std::vector<Pixel> pixels(size.width * size.height);
    for (uint32_t y = 0; y < size.height; ++y) {
        for (uint32_t x = 0; x < size.width; ++x) {
            int d = static_cast<int>(2.7f * std::sin(.52f * x + .19f * y) + 1.8f * std::cos(.71f * y));
            auto level = [d](int base) { return static_cast<uint8_t>(base + d); };
            Pixel p{level(52), level(67), level(81), 137};
            if (y >= 64 && y < 120) p = {level(145), level(156), level(160), 137};
            if (y >= 80 && y < 104) p = {255, level(244), level(237), 137};
            pixels[y * size.width + x] = p;
        }
    }
    auto input = Upload(gpu, size, DXGI_FORMAT_B8G8R8A8_UNORM, pixels);
    settings.moonModel = 2;
    settings.shaderPreset = 0;
    settings.enhanceFaces = true;
    settings.neuralTextureUpscaling = false;
    int previousCore = 0, previousGlow = 0;
    for (uint32_t count : {1u, 2u}) {
        settings.passes = count;
        ID3D11Texture2D* output = nullptr;
        RectI rect{};
        if (!input || !nr.UpdateSettings(settings, error) ||
            !nr.Process(input.Get(), crop, 0, 1, true, {}, output, rect, error)) return false;
        const auto result = Readback<Pixel>(gpu, output);
        if (rect != crop || result.size() != pixels.size()) return false;
        int core = 0, glow = 0;
        for (uint32_t y = 0; y < size.height; ++y) {
            for (uint32_t x = 0; x < size.width; ++x) {
                const auto p = pixels[y * size.width + x];
                const auto q = result[y * size.width + x];
                if (q.alpha != p.alpha || q.red == 255 || q.green == 255 || (q.blue == 255 && p.blue != 255)) {
                    error = L"V2 strip light clipped a channel or changed alpha";
                    return false;
                }
                if (x < 64 || x >= 576) continue;
                if (y >= 84 && y < 100) core += q.green - p.green;
                if (y >= 69 && y < 77) glow += q.green - p.green;
            }
        }
        constexpr int coreCount = 512 * 16, glowCount = 512 * 8;
        if (core < previousCore + coreCount / 2 || glow > previousGlow - glowCount / 2) {
            error = L"V2 strip light lost its bright core or glow contrast";
            return false;
        }
        previousCore = core;
        previousGlow = glow;
        wprintf(L"  V2 strip light x%u, core %+.2f and glow %+.2f levels\n",
                count, double(core) / coreCount, double(glow) / glowCount);
    }
    return true;
}

bool CheckLightDepth(GpuDevice& gpu, NeuralBridge& nr, NeuralSettings settings, NeuralSurfaceGuide guide,
                     std::wstring& error) {
    // Hold the color, receiver depth and motion fixed. Only move the source
    // in depth, or move a narrow occluder between the source and receiver.
    constexpr Size size{384, 216};
    constexpr RectI crop{0, 0, 384, 216};
    struct Depth { float inverse, confidence, independent, nearWeight; };
    std::vector<Pixel> pixels(size.width * size.height);
    for (uint32_t y = 0; y < size.height; ++y) {
        for (uint32_t x = 0; x < size.width; ++x) {
            const auto v = static_cast<uint8_t>(61 + 7 * std::sin(.64f * x + .28f * y));
            pixels[y * size.width + x] = y >= 90 && y < 108 ? Pixel{208, 236, 249, 171} : Pixel{v, v, v, 171};
        }
    }
    auto input = Upload(gpu, size, DXGI_FORMAT_B8G8R8A8_UNORM, pixels);
    if (!input) return false;
    settings.neuralTextureUpscaling = false;
    settings.shaderPreset = 0;
    settings.moonModel = 2;
    guide.inverseFrame[0] = 1.f / size.width;
    guide.inverseFrame[1] = 1.f / size.height;
    auto measure = [&](Depth emitter, float blocker, bool cut, double& green, bool narrow = false) {
        std::vector<Depth> depths(pixels.size(), {0, 1, 0, 0});
        std::fill_n(depths.begin() + 90 * size.width, 18 * size.width, emitter);
        // A narrow blocker near the receiver misses the midpoint of every
        // ray from this strip. Only intermediate visibility samples find it.
        const int begin = narrow ? 124 : 108;
        const int rows = narrow ? 4 : 12;
        std::fill_n(depths.begin() + begin * size.width, rows * size.width, Depth{blocker, 1, 0, 0});
        const auto z = Upload(gpu, size, DXGI_FORMAT_R32G32B32A32_FLOAT, depths);
        ComPtr<ID3D11ShaderResourceView> view;
        if (!z || FAILED(gpu.Device()->CreateShaderResourceView(z.Get(), nullptr, &view))) return false;
        guide.depth = view.Get();
        guide.cutIndex = cut ? 1 : 0;
        nr.SetSurfaceGuide(guide);
        ID3D11Texture2D* output = nullptr;
        RectI rect{};
        if (!nr.Process(input.Get(), crop, 0, 1, true, {}, output, rect, error)) return false;
        const auto result = Readback<Pixel>(gpu, output);
        if (rect != crop || result.size() != pixels.size()) return false;
        int sum = 0;
        for (int y = 132; y < 138; ++y)
            for (int x = 48; x < 336; ++x) sum += result[y * size.width + x].green;
        green = double(sum) / (288 * 6);
        return true;
    };
    for (uint32_t count : {1u, 2u}) {
        settings.passes = count;
        double lit, distant, blocked, unknown, cut, moving, thin;
        if (!nr.UpdateSettings(settings, error) ||
            !measure({0, 1, 0, 0}, 0, false, lit) || !measure({-.6f, 1, 0, 0}, 0, false, distant) ||
            !measure({0, 1, 0, 0}, .6f, false, blocked) || !measure({0, 0, 0, 0}, 0, false, unknown) ||
            !measure({0, 1, 1, 0}, 0, false, moving) || !measure({0, 1, 0, 0}, 0, true, cut) ||
            !measure({0, 1, 0, 0}, .6f, false, thin, true)) return false;
        wprintf(L"  V2 light depth x%u, lit %.2f, distant %.2f, blocked %.2f, unknown %.2f, moving %.2f, cut %.2f\n",
                count, lit, distant, blocked, unknown, moving, cut);
        wprintf(L"  V2 narrow blocker x%u, green %.2f vs unobstructed %.2f\n", count, thin, lit);
        if (lit <= thin + .4 || lit <= distant + .4 || lit <= blocked + .4 || lit <= unknown + .4 ||
            std::abs(unknown - cut) > .05 || std::abs(moving - cut) > .05) {
            error = L"V2 source depth, occlusion or low-confidence lighting fallback failed";
            return false;
        }
    }
    return true;
}

// The high-frequency panel has already been sampled at native resolution.
// Its lower-frequency neighbor lost contrast. Require useful restoration
// on that neighbor and measure the added energy on the exposed detail.
bool CheckTextureBandwidth(GpuDevice& gpu, NeuralBridge& nr, NeuralSettings settings, std::wstring& error) {
    constexpr Size size{672, 400};
    constexpr RectI crop{16, 20, 656, 380};
    std::vector<Pixel> pixels(size.width * size.height);
    std::vector<float> target(pixels.size());
    for (uint32_t y = 0; y < size.height; ++y) {
        for (uint32_t x = 0; x < size.width; ++x) {
            const bool sharp = x >= size.width / 2;
            const float warp = std::sin(.037f * y);
            const float weave = sharp
                ? 16.f * std::sin(2.11f * x + .37f * y + warp) + 14.f * std::cos(.62f * x - 2.24f * y)
                : 16.f * std::sin(1.13f * x + .24f * y + warp) + 14.f * std::cos(.35f * x - 1.18f * y);
            const auto i = y * size.width + x;
            target[i] = 123.f + weave;
            const auto value = static_cast<uint8_t>(std::lround(123.f + (sharp ? 1.f : .58f) * weave));
            pixels[i] = {value, value, value, 143};
        }
    }
    auto input = Upload(gpu, size, DXGI_FORMAT_B8G8R8A8_UNORM, pixels);
    settings.moonModel = 2;
    settings.shaderPreset = 0;
    settings.enhanceFaces = true;
    for (uint32_t passes : {1u, 2u}) {
        settings.passes = passes;
        double energy[2]{}, softError[2]{};
        int samples[2]{};
        std::vector<Pixel> off;
        for (int mode : {0, 1}) {
            settings.neuralTextureUpscaling = mode != 0;
            ID3D11Texture2D* output = nullptr;
            RectI rect;
            if (!input || !nr.UpdateSettings(settings, error) ||
                !nr.Process(input.Get(), crop, 0, 1, true, {}, output, rect, error)) return false;
            auto result = Readback<Pixel>(gpu, output);
            if (rect != RectI{0, 0, crop.Width(), crop.Height()} ||
                result.size() != static_cast<size_t>(crop.Width()) * crop.Height()) return false;
            for (int y = 24; y < crop.Height() - 24; ++y) {
                for (int x = 24; x < crop.Width() - 24; ++x) {
                    if (std::abs(x - crop.Width() / 2) < 24) continue;
                    const int panel = x >= crop.Width() / 2;
                    const auto j = y * crop.Width() + x;
                    if (result[j].alpha != 143) return false;
                    if (!panel) {
                        const double d = result[j].green - target[(y + crop.top) * size.width + x + crop.left];
                        softError[mode] += d * d;
                    }
                    if (mode) {
                        const int delta = result[j].green - off[j].green;
                        energy[panel] += delta * delta;
                        ++samples[panel];
                    }
                }
            }
            if (!mode) off = std::move(result);
        }
        const double soft = std::sqrt(energy[0] / samples[0]), sharp = std::sqrt(energy[1] / samples[1]);
        wprintf(L"  V2 bandwidth x%u, texture RMS soft %.3f, sharp %.3f, soft RMSE %.3f to %.3f\n",
                passes, soft, sharp, std::sqrt(softError[0] / samples[0]), std::sqrt(softError[1] / samples[0]));
        if (softError[1] >= .90 * softError[0] || sharp > soft) {
            error = L"V2 texture did not distinguish the softened weave from already sharp threads";
            return false;
        }
    }
    return true;
}

bool CheckTextureRecovery(GpuDevice& gpu, NeuralBridge& nr, NeuralSettings settings, std::wstring& error) {
    // The lost contrast is known. A nonzero toggle by itself does not
    // establish that the reconstruction moved closer to the source.
    constexpr Size size{320, 192};
    constexpr RectI crop{0, 0, 320, 192};
    std::vector<Pixel> pixels(size.width * size.height);
    std::vector<float> target(pixels.size());
    for (uint32_t y = 0; y < size.height; ++y) {
        for (uint32_t x = 0; x < size.width; ++x) {
            const float warp = 2.f * std::sin(.063f * y);
            const float relief = 13.f * std::sin(1.35f * x + .43f * y + warp) +
                                 10.f * std::cos(.66f * x - 1.51f * y);
            const auto value = static_cast<uint8_t>(std::lround(109.f + .52f * relief));
            const size_t i = y * size.width + x;
            target[i] = 109.f + relief;
            pixels[i] = {value, value, value, 151};
        }
    }
    auto input = Upload(gpu, size, DXGI_FORMAT_B8G8R8A8_UNORM, pixels);
    settings.moonModel = 2;
    settings.shaderPreset = 0;
    settings.enhanceFaces = true;
    for (uint32_t count : {1u, 2u}) {
        settings.passes = count;
        double mse[2]{};
        for (int mode : {0, 1}) {
            settings.neuralTextureUpscaling = mode != 0;
            ID3D11Texture2D* output = nullptr;
            RectI rect;
            if (!input || !nr.UpdateSettings(settings, error) ||
                !nr.Process(input.Get(), crop, 0, 1, true, {}, output, rect, error)) return false;
            const auto result = Readback<Pixel>(gpu, output);
            if (rect != crop || result.size() != pixels.size()) return false;
            for (size_t i = 0; i < pixels.size(); ++i) {
                if (result[i].alpha != pixels[i].alpha) return false;
                const double residual = result[i].green - target[i];
                mse[mode] += residual * residual / static_cast<double>(pixels.size());
            }
        }
        wprintf(L"  V2 fabric x%u, RMSE %.3f off, %.3f on\n", count, std::sqrt(mse[0]), std::sqrt(mse[1]));
        if (mse[1] >= mse[0] * .90) {
            error = L"V2 texture did not recover the softened pattern";
            return false;
        }
    }
    return true;
}

bool CheckV2(GpuDevice& gpu, NeuralBridge& nr, NeuralSettings settings, std::wstring& error) {
    constexpr Size size{197, 131};
    constexpr RectI crop{3, 5, 194, 126};
    const RectI area{0, 0, crop.Width(), crop.Height()};
    auto pixels = Frame(size, 0);
    for (int y = 8; y < 24; ++y)
        for (int x = 6; x < 86; ++x) {
            const uint8_t c = x % 2 ? 255 : 0;
            pixels[y * size.width + x] = {c, c, c, 255};
        }
    auto input = Upload(gpu, size, DXGI_FORMAT_B8G8R8A8_UNORM, pixels);
    auto moved = Upload(gpu, size, DXGI_FORMAT_B8G8R8A8_UNORM, Frame(size, 1));
    if (!input || !moved) return false;
    ID3D11Texture2D* output = nullptr;
    RectI rect;
    const int64_t start = QpcNow();
    const auto draw = [&](ID3D11Texture2D* source, int i, bool reset, const NeuralSurfaceGuide& guide = {}) {
        nr.SetSurfaceGuide(guide);
        if (!nr.Process(source, crop, start + i * 1000, i, reset, {}, output, rect, error) || rect != area)
            return std::vector<Pixel>{};
        return Readback<Pixel>(gpu, output);
    };
    if (!nr.UpdateSettings(settings, error)) return false;
    const auto v1 = draw(input.Get(), 1, true);
    settings.moonModel = 2;
    if (!nr.UpdateSettings(settings, error)) return false;
    const auto single = draw(input.Get(), 2, false);
    settings.neuralTextureUpscaling = true;
    if (!nr.UpdateSettings(settings, error)) return false;
    const auto texture = draw(input.Get(), 3, false);
    if (single.size() != static_cast<size_t>(crop.Width()) * crop.Height() || texture.size() != single.size() ||
        v1.size() != single.size() || single == v1 || texture == single) {
        error = L"Model or Neural Texture Upscaling switch had no effect";
        return false;
    }
    for (int y = crop.top; y < crop.bottom; ++y)
        for (int x = crop.left; x < crop.right; ++x) {
            const Pixel& p = pixels[y * size.width + x];
            const Pixel& t = texture[(y - crop.top) * crop.Width() + x - crop.left];
            if (t.alpha != p.alpha || (p.alpha == 255 && p != t)) {
                error = L"Texture reconstruction changed alpha or the black and white overlay";
                return false;
            }
        }
    for (const uint32_t count : {2u, 3u, 20u}) {
        settings.passes = count;
        if (!nr.UpdateSettings(settings, error)) return false;
        const auto result = draw(input.Get(), 4, true);
        if (result.size() != single.size() || result == texture || draw(input.Get(), 5, true) != result) {
            error = L"Invalid multi-pass v2 output or history not reset";
            return false;
        }
    }
    settings.moonModel = 1;
    settings.passes = 1;
    if (!nr.UpdateSettings(settings, error) || draw(input.Get(), 6, false) != v1) {
        error = L"Texture upscaling leaked back into MoonNR v1";
        return false;
    }
    settings.moonModel = 2;
    settings.neuralTextureUpscaling = false;
    if (!nr.UpdateSettings(settings, error)) return false;
    const auto cold = draw(moved.Get(), 8, true);
    if (cold.empty() || draw(input.Get(), 9, true) != single ||
        draw(moved.Get(), 11, false) != cold || draw(input.Get(), 12, false, {.skipHistory = true}) != single ||
        draw(moved.Get(), 13, false) != cold) {
        error = L"Stale lighting after a gap, cut or generated frame";
        return false;
    }
    // Supply the same D3D11 resource types used by SharedMotion. A depth
    // discontinuity must affect the shading, but never on the GPU cut flag.
    struct Float4 { float x, y, z, w; };
    std::vector<Float4> depth(size.width * size.height, {0, 1, 0, 0});
    for (uint32_t i = 0; i < depth.size(); ++i) depth[i].x = (i % size.width / 9) % 2 ? .7f : 0.f;
    const auto z = Upload(gpu, size, DXGI_FORMAT_R32G32B32A32_FLOAT, depth);
    ComPtr<ID3D11ShaderResourceView> depthView, flowView, statsView;
    if (!z || FAILED(gpu.Device()->CreateShaderResourceView(z.Get(), nullptr, &depthView))) return false;
    ComPtr<ID3D11Texture2D> flow;
    D3D11_TEXTURE2D_DESC d{};
    z->GetDesc(&d);
    d.Width = d.Height = 1;
    d.ArraySize = 2;
    const Float4 backward{-1, 0, 1, 0}, forward{1, 0, 1, 0};
    D3D11_SUBRESOURCE_DATA slices[]{{&forward, sizeof(Float4), 0}, {&backward, sizeof(Float4), 0}};
    if (FAILED(gpu.Device()->CreateTexture2D(&d, slices, &flow)) ||
        FAILED(gpu.Device()->CreateShaderResourceView(flow.Get(), nullptr, &flowView))) return false;
    ComPtr<ID3D11Buffer> stats;
    D3D11_BUFFER_DESC b{};
    b.ByteWidth = 2 * sizeof(UINT);
    b.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SHADER_RESOURCE_VIEW_DESC view{};
    view.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    view.Format = DXGI_FORMAT_R32_UINT;
    view.Buffer.NumElements = 2;
    const UINT flags[]{0, 1};
    D3D11_SUBRESOURCE_DATA data{flags, 0, 0};
    if (FAILED(gpu.Device()->CreateBuffer(&b, &data, &stats)) ||
        FAILED(gpu.Device()->CreateShaderResourceView(stats.Get(), &view, &statsView))) return false;
    NeuralSurfaceGuide guide{flowView.Get(), nullptr, statsView.Get(), 0, {1, 1},
                             {1.f / crop.Width(), 1.f / crop.Height()}};
    if (draw(input.Get(), 14, true) != single) return false;
    const auto reprojected = draw(moved.Get(), 15, false, guide);
    NeuralSurfaceGuide interpolated;
    interpolated.interpolated = true;
    if (draw(input.Get(), 20, true) != single ||
        draw(moved.Get(), 21, false, interpolated) != cold ||
        draw(moved.Get(), 22, false, interpolated) != cold ||
        draw(moved.Get(), 23, false, guide) != reprojected) {
        error = L"Generated frames contaminated real capture history";
        return false;
    }
    guide.depth = depthView.Get();
    const auto shaded = draw(moved.Get(), 24, true, guide);
    // Parallax can have different near weights for identical geometry
    // after a reset. MoonNR must not interpret those as distance.
    for (auto& sample : depth) sample.w = sample.x > 0.f ? 1.f : 0.f;
    const auto nearDepth = Upload(gpu, size, DXGI_FORMAT_R32G32B32A32_FLOAT, depth);
    ComPtr<ID3D11ShaderResourceView> nearView;
    if (!nearDepth || FAILED(gpu.Device()->CreateShaderResourceView(nearDepth.Get(), nullptr, &nearView))) return false;
    guide.depth = nearView.Get();
    if (draw(moved.Get(), 24, true, guide) != shaded) {
        error = L"Parallax near weight changed MoonNR shading";
        return false;
    }
    guide.depth = depthView.Get();
    guide.cutIndex = 1;
    if (reprojected.size() != cold.size() || reprojected == cold || shaded.size() != cold.size() ||
        shaded == cold || draw(moved.Get(), 25, false, guide) != cold || draw(input.Get(), 26, true) != single) {
        error = L"V2 motion, depth, cut flag or one-frame guide lifetime failed";
        return false;
    }
    // A color-only frame must neither inherit the borrowed guide nor keep
    // estimates across a nonmonotonic clock, a long pause or a crop shift.
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    const auto discontinuity = [&](int64_t timestamp, RectI window) {
        return nr.Process(moved.Get(), window, timestamp, 27, false, {}, output, rect, error) &&
               Readback<Pixel>(gpu, output) == cold;
    };
    if (!discontinuity(start, crop) || draw(input.Get(), 26, true) != single ||
        !discontinuity(start + frequency.QuadPart, crop)) {
        error = L"Surface history survived a timestamp discontinuity";
        return false;
    }
    RectI shifted = crop;
    ++shifted.left;
    ++shifted.right;
    if (!nr.Process(input.Get(), shifted, start + 28000, 28, true, {}, output, rect, error) ||
        draw(moved.Get(), 29, false) != cold) {
        error = L"Surface history survived a crop offset change";
        return false;
    }
    if (!CheckLightDepth(gpu, nr, settings, guide, error)) return false;
    settings.intensityPercent = 0;
    if (!nr.UpdateSettings(settings, error) ||
        !nr.Process(input.Get(), crop, start, 30, false, {}, output, rect, error) ||
        output != input.Get() || rect != crop) return false;
    wprintf(L"  V2 model, texture, overlay, alpha, gaps, depth, motion, GPU cut and 1/2/3/20 passes passed\n");
    return true;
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
    NeuralSettings v2 = settings;
    v2.moonModel = 2;
    v2.neuralTextureUpscaling = true;
    wprintf(L"MoonNR fixture on %ls\n", adapter->name.c_str());
    if (!nr || !CheckSdr(*gpu, *nr, settings, error) || !CheckHdr(*gpu, *nr, settings, error) ||
        !CheckMaterials(*gpu, *nr, settings, error) ||
        !CheckFaceToggle(*gpu, *nr, settings, error) ||
        !CheckV2(*gpu, *nr, settings, error) || !CheckMaterials(*gpu, *nr, v2, error) ||
        !CheckGameplayLighting(*gpu, *nr, v2, error) ||
        !CheckSharedCast(*gpu, *nr, v2, error) ||
        !CheckTextureRecovery(*gpu, *nr, v2, error) ||
        !CheckTextureBandwidth(*gpu, *nr, v2, error) ||
        !CheckStripLight(*gpu, *nr, v2, error) ||
        !CheckMovingGloss(*gpu, *nr, v2, error) ||
        !CheckFaceToggle(*gpu, *nr, v2, error) || !CheckHdr(*gpu, *nr, v2, error) ||
        (!adapter->isSoftware && !TimeShaders(*gpu, *nr, settings, error))) {
        fwprintf(stderr, L"MoonNR GPU fixture failed. %ls\n", error.c_str());
        return 1;
    }
    return 0;
}
