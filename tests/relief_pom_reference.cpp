// Usage: relief_pom_reference 5060|3050|6500 <path to relief_pom_reference.hlsl>
#include "gpu/gpu_device.h"

#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using Microsoft::WRL::ComPtr;
using moonsr::GpuDevice;

constexpr UINT Width = 64;
constexpr unsigned Centre = 32;
constexpr double TolerancePx = 0.15;
using Profile = std::array<float, Width>;

struct Ray {
    float travelPixels;
    float currentShare;
    uint32_t stepsPerSide;
    uint32_t generated;
};
static_assert(sizeof(Ray) == 16);

struct Case {
    const char* name;
    Ray ray;
    Profile current;
    Profile previous{};
};

Profile Flat(float height) {
    Profile profile;
    profile.fill(height);
    return profile;
}

std::vector<Case> Cases() {
    Profile ramp{};
    for (unsigned x = 0; x < Width; ++x)
        ramp[x] = std::clamp(-0.34f + 0.09f * (static_cast<int>(x) - static_cast<int>(Centre)), -0.95f, 0.95f);

    Profile trench = Flat(0.72f);
    trench[Centre + 2] = -0.5f;

    // The negative plateau would intersect the ray after the foreground ridge.
    Profile ridge = Flat(-0.55f);
    ridge[Centre + 2] = ridge[Centre + 3] = 0.92f;
    ridge[Centre - 2] = ridge[Centre - 3] = 0.92f;

    // The foreground peak lies between coarse probes, above the ray at its apex.
    Profile isolated = Flat(-0.65f);
    isolated[Centre + 2] = 0.76f;

    return {
        {"flat neutral", {3, 1, 3, 0}, Flat(0)},
        {"constant positive", {3, 1, 3, 0}, Flat(0.73f)},
        {"constant negative", {-3, 1, 3, 0}, Flat(-0.61f)},
        {"short one-step", {0.7f, 1, 1, 0}, Flat(0.63f)},
        {"short two-step", {-1.6f, 1, 2, 0}, ramp},
        {"ramp forward", {3, 1, 3, 0}, ramp},
        {"ramp backward", {-3, 1, 3, 0}, ramp},
        {"narrow trench", {3, 1, 3, 0}, trench},
        {"front ridge forward", {3, 1, 3, 0}, ridge},
        {"front ridge backward", {-3, 1, 3, 0}, ridge},
        {"generated height blend", {3, 0.25f, 3, 1}, Flat(0.8f), Flat(-0.4f)},
        {"isolated ridge at 2.8px", {2.8f, 1, 3, 0}, isolated},
    };
}

double Sample(const Profile& profile, double x) {
    x = std::clamp(x, 0.0, static_cast<double>(Width - 1));
    const auto i = static_cast<unsigned>(x);
    return i == Width - 1 ? profile[i] :
           std::lerp(static_cast<double>(profile[i]), static_cast<double>(profile[i + 1]), x - i);
}

double Reference(const Case& test) {
    const auto signedDistance = [&](double z) {
        const double x = Centre + z * test.ray.travelPixels;
        const double current = Sample(test.current, x);
        const double height = test.ray.generated ?
            std::lerp(Sample(test.previous, x), current, static_cast<double>(test.ray.currentShare)) : current;
        return z - height;
    };

    constexpr unsigned Divisions = 65536;
    double nearZ = 1;
    double nearDistance = signedDistance(nearZ);
    if (nearDistance <= 0.0) return nearZ;
    for (unsigned i = 1; i <= Divisions; ++i) {
        const double farZ = 1 - 2.0 * i / Divisions;
        const double farDistance = signedDistance(farZ);
        if (farDistance <= 0.0)
            return std::lerp(nearZ, farZ, nearDistance / (nearDistance - farDistance));
        nearZ = farZ;
        nearDistance = farDistance;
    }
    return 0;
}

void Check(HRESULT hr, const char* message) {
    if (FAILED(hr)) {
        std::cerr << message << " HRESULT=0x" << std::hex << static_cast<unsigned>(hr) << '\n';
        throw std::runtime_error(message);
    }
}

ComPtr<ID3D11Buffer> MakeBuffer(ID3D11Device* device, UINT stride, UINT count, UINT bind, const void* data) {
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = stride * count;
    desc.BindFlags = bind;
    desc.Usage = data ? D3D11_USAGE_IMMUTABLE : D3D11_USAGE_DEFAULT;
    desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    desc.StructureByteStride = stride;
    const D3D11_SUBRESOURCE_DATA init{data, 0, 0};
    ComPtr<ID3D11Buffer> buffer;
    Check(device->CreateBuffer(&desc, data ? &init : nullptr, &buffer), "structured buffer creation failed");
    return buffer;
}

std::vector<float> Run(GpuDevice& gpu, const wchar_t* shaderPath, const std::vector<Case>& cases) {
    auto* device = gpu.Device();
    auto* ctx = gpu.Context();
    ComPtr<ID3DBlob> bytecode, errors;
    const HRESULT compile = D3DCompileFromFile(shaderPath, nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, "main", "cs_5_0",
                                              D3DCOMPILE_ENABLE_STRICTNESS, 0, &bytecode, &errors);
    if (errors) std::cerr.write(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
    Check(compile, "compute shader compilation failed");
    ComPtr<ID3D11ComputeShader> shader;
    Check(device->CreateComputeShader(bytecode->GetBufferPointer(), bytecode->GetBufferSize(), nullptr, &shader),
          "compute shader creation failed");

    const auto count = static_cast<UINT>(cases.size());
    std::vector<Ray> rays;
    std::vector<float> pixels;
    for (const auto& test : cases) {
        rays.push_back(test.ray);
        pixels.insert(pixels.end(), test.current.begin(), test.current.end());
        pixels.insert(pixels.end(), test.previous.begin(), test.previous.end());
    }

    const auto input = MakeBuffer(device, sizeof(Ray), count, D3D11_BIND_SHADER_RESOURCE, rays.data());
    D3D11_SHADER_RESOURCE_VIEW_DESC rayViewDesc{};
    rayViewDesc.Format = DXGI_FORMAT_UNKNOWN;
    rayViewDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    rayViewDesc.Buffer.NumElements = count;
    ComPtr<ID3D11ShaderResourceView> rayView;
    Check(device->CreateShaderResourceView(input.Get(), &rayViewDesc, &rayView), "ray SRV creation failed");

    D3D11_TEXTURE2D_DESC texDesc{};
    texDesc.Width = Width;
    texDesc.Height = count * 2;
    texDesc.ArraySize = texDesc.MipLevels = texDesc.SampleDesc.Count = 1;
    texDesc.Format = DXGI_FORMAT_R32_FLOAT;
    texDesc.Usage = D3D11_USAGE_IMMUTABLE;
    texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA texData{pixels.data(), Width * sizeof(float), 0};
    ComPtr<ID3D11Texture2D> texture;
    Check(device->CreateTexture2D(&texDesc, &texData, &texture), "height texture creation failed");
    ComPtr<ID3D11ShaderResourceView> textureView;
    Check(device->CreateShaderResourceView(texture.Get(), nullptr, &textureView), "height SRV creation failed");

    D3D11_SAMPLER_DESC samplerDesc{};
    samplerDesc.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    samplerDesc.AddressU = samplerDesc.AddressV = samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    samplerDesc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    samplerDesc.MaxAnisotropy = 1;
    ComPtr<ID3D11SamplerState> sampler;
    Check(device->CreateSamplerState(&samplerDesc, &sampler), "bilinear sampler creation failed");

    const auto output = MakeBuffer(device, sizeof(float), count, D3D11_BIND_UNORDERED_ACCESS, nullptr);
    D3D11_UNORDERED_ACCESS_VIEW_DESC resultDesc{};
    resultDesc.Format = DXGI_FORMAT_UNKNOWN;
    resultDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    resultDesc.Buffer.NumElements = count;
    ComPtr<ID3D11UnorderedAccessView> result;
    Check(device->CreateUnorderedAccessView(output.Get(), &resultDesc, &result), "result UAV creation failed");

    D3D11_BUFFER_DESC readbackDesc{};
    readbackDesc.ByteWidth = sizeof(float) * count;
    readbackDesc.Usage = D3D11_USAGE_STAGING;
    readbackDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Buffer> readback;
    Check(device->CreateBuffer(&readbackDesc, nullptr, &readback), "readback buffer creation failed");

    ID3D11ShaderResourceView* inputs[]{rayView.Get(), textureView.Get()};
    ID3D11SamplerState* samplers[]{sampler.Get()};
    ID3D11UnorderedAccessView* results[]{result.Get()};
    ctx->CSSetShader(shader.Get(), nullptr, 0);
    ctx->CSSetShaderResources(0, 2, inputs);
    ctx->CSSetSamplers(0, 1, samplers);
    ctx->CSSetUnorderedAccessViews(0, 1, results, nullptr);
    ctx->Dispatch(count, 1, 1);
    ctx->ClearState();
    ctx->CopyResource(readback.Get(), output.Get());

    std::vector<float> hits(count);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    Check(ctx->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped), "GPU result readback failed");
    std::copy_n(static_cast<const float*>(mapped.pData), count, hits.begin());
    ctx->Unmap(readback.Get(), 0);
    return hits;
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 3) {
        std::cerr << "Usage: relief_pom_reference 5060|3050|6500 <shader path>\n";
        return 2;
    }
    try {
        const std::wstring_view adapterName = argv[1];
        if (adapterName != L"5060" && adapterName != L"3050" && adapterName != L"6500")
            throw std::runtime_error("Expected a GPU selector of 5060, 3050, or 6500");
        std::unique_ptr<GpuDevice> gpu;
        std::wstring error;
        for (const auto& adapter : GpuDevice::EnumerateAdapters()) {
            if (adapter.name.find(adapterName) == std::wstring::npos) continue;
            gpu = GpuDevice::Create(&adapter.luid, error);
            std::wcerr << L"Adapter: " << adapter.name << L'\n';
            break;
        }
        if (!gpu) {
            if (!error.empty()) std::wcerr << error << L'\n';
            throw std::runtime_error("Could not open the requested adapter");
        }

        const auto cases = Cases();
        const auto hits = Run(*gpu, argv[2], cases);
        bool passed = true;
        std::cout << std::fixed << std::setprecision(5)
                  << "case,gpu_z,cpu_z,error_pixels,result\n";
        for (size_t i = 0; i < cases.size(); ++i) {
            const auto& test = cases[i];
            const double expected = Reference(test);
            const double pixelError = std::abs((expected - hits[i]) * test.ray.travelPixels);
            const bool valid = std::isfinite(hits[i]) && std::abs(hits[i]) <= 1.0f;
            const bool pass = valid && pixelError <= TolerancePx;
            std::cout << test.name << ',' << hits[i] << ',' << expected << ',' << pixelError << ','
                      << (pass ? "pass" : "fail") << '\n';
            passed &= pass;
        }
        return passed ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
