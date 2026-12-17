#include "diag/hardware_video.h"
#include "diag/lossless_movie.h"
#include "core/log.h"
#include <d3d11.h>
#include <wrl/client.h>
#include <algorithm>
#include "diag/third_party/amf/core/Factory.h"
#include "diag/third_party/amf/core/Buffer.h"
#include "diag/third_party/amf/components/VideoConverter.h"
#include "diag/third_party/amf/components/VideoEncoderVCE.h"

namespace moonsr {
namespace {
using namespace amf;
bool Check(AMF_RESULT result, const wchar_t* operation) {
    if (result == AMF_OK) return true;
    MSR_LOG_WARN(L"AMF {} failed with status {}", operation, static_cast<int>(result));
    return false;
}

// Low-latency, no B frames. Wait only on the worker and bound driver polling.
bool Receive(AMFComponent* component, AMFDataPtr& data) {
    const auto deadline = GetTickCount64() + 1500;
    do {
        const auto status = component->QueryOutput(&data);
        if (status == AMF_OK && data) return true;
        if (status != AMF_REPEAT && status != AMF_OK) return Check(status, L"query");
        Sleep(1);
    } while (GetTickCount64() < deadline);
    MSR_LOG_WARN(L"AMF output timed out");
    return false;
}

class AmfRecorder final : public HardwareVideo {
    HMODULE dll_ = nullptr;
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    AMFContextPtr context_;
    AMFComponentPtr convert_, encoder_;
    uint32_t width_ = 0, height_ = 0;
    bool first_ = true;
    LosslessMovie movie_;
public:
    const char* Name() const override { return "AMD AMF H.264"; }
    ~AmfRecorder() override {
        if (encoder_) { encoder_->Terminate(); encoder_.Release(); }
        if (convert_) { convert_->Terminate(); convert_.Release(); }
        if (context_) { context_->Terminate(); context_.Release(); }
        if (dll_) FreeLibrary(dll_);
    }
    bool Open(IDXGIAdapter* adapter, uint32_t w, uint32_t h) {
        width_ = (w + 1) & ~1u;
        height_ = (h + 1) & ~1u;
        dll_ = LoadLibraryExW(AMF_DLL_NAME, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll_) return false;
        auto init = reinterpret_cast<AMFInit_Fn>(GetProcAddress(dll_, AMF_INIT_FUNCTION_NAME));
        AMFFactory* factory = nullptr;
        if (!init || !Check(init(AMF_FULL_VERSION, &factory), L"runtime")) return false;
        if (FAILED(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
            D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
            D3D11_SDK_VERSION, &device_, nullptr, nullptr))) return false;

        if (!Check(factory->CreateContext(&context_), L"context") ||
            !Check(context_->InitDX11(device_.Get()), L"DX11") ||
            !Check(factory->CreateComponent(context_, AMFVideoEncoderVCE_AVC, &encoder_), L"AVC") ||
            !Check(factory->CreateComponent(context_, AMFVideoConverter, &convert_), L"converter")) return false;
        const auto bitrate = std::clamp(w * h * 4u, 1500000u, 40000000u);
        return Check(convert_->SetProperty(AMF_VIDEO_CONVERTER_MEMORY_TYPE, AMF_MEMORY_DX11), L"converter memory") &&
            Check(convert_->SetProperty(AMF_VIDEO_CONVERTER_OUTPUT_FORMAT, AMF_SURFACE_NV12), L"NV12") &&
            Check(convert_->Init(AMF_SURFACE_BGRA, width_, height_), L"converter init") &&
            Check(encoder_->SetProperty(AMF_VIDEO_ENCODER_USAGE, AMF_VIDEO_ENCODER_USAGE_ULTRA_LOW_LATENCY), L"usage") &&
            Check(encoder_->SetProperty(AMF_VIDEO_ENCODER_FRAMESIZE, AMFConstructSize(width_, height_)), L"size") &&
            Check(encoder_->SetProperty(AMF_VIDEO_ENCODER_FRAMERATE, AMFConstructRate(30, 1)), L"rate") &&
            Check(encoder_->SetProperty(AMF_VIDEO_ENCODER_TARGET_BITRATE, static_cast<amf_int64>(bitrate)), L"bitrate") &&
            Check(encoder_->SetProperty(AMF_VIDEO_ENCODER_B_PIC_PATTERN, 0), L"B frames") &&
            Check(encoder_->SetProperty(AMF_VIDEO_ENCODER_IDR_PERIOD, 60), L"IDR period") &&
            Check(encoder_->Init(AMF_SURFACE_NV12, width_, height_), L"encoder init");
    }

    bool Append(const std::filesystem::path& path, uint32_t w, uint32_t h,
                const std::vector<uint8_t>& bgra, uint32_t us) override {
        if (((w + 1) & ~1u) != width_ || ((h + 1) & ~1u) != height_) return false;
        AMFSurfacePtr input;
        if (!Check(context_->AllocSurface(AMF_MEMORY_HOST, AMF_SURFACE_BGRA, width_, height_, &input), L"surface"))
            return false;
        auto* plane = input->GetPlaneAt(0);
        auto* dst = static_cast<uint8_t*>(plane->GetNative());
        for (uint32_t y = 0; y < height_; ++y, dst += plane->GetHPitch()) {
            const auto* src = bgra.data() + std::min(y, h - 1) * w * 4;
            memcpy(dst, src, w * 4);
            if (w != width_) memcpy(dst + w * 4, src + w * 4 - 4, 4);
        }
        input->SetPts(us * 10LL);
        AMFDataPtr nv12, compressed;
        if (!Check(convert_->SubmitInput(input), L"convert") || !Receive(convert_, nv12)) return false;
        if (first_) {
            nv12->SetProperty(AMF_VIDEO_ENCODER_FORCE_PICTURE_TYPE, AMF_VIDEO_ENCODER_PICTURE_TYPE_IDR);
            nv12->SetProperty(AMF_VIDEO_ENCODER_INSERT_SPS, true);
            nv12->SetProperty(AMF_VIDEO_ENCODER_INSERT_PPS, true);
        }
        if (!Check(encoder_->SubmitInput(nv12), L"submit") || !Receive(encoder_, compressed)) return false;
        AMFBufferPtr bits(compressed);
        first_ = false;
        return bits && movie_.AppendAvc(path, width_, height_, static_cast<const uint8_t*>(bits->GetNative()),
                                        bits->GetSize(), us);
    }
    bool Finish(uint32_t us) override { return movie_.Finish(us); }
};
} // namespace

std::unique_ptr<HardwareVideo> OpenAmf(IDXGIAdapter* adapter, uint32_t w, uint32_t h) {
    auto recorder = std::make_unique<AmfRecorder>();
    if (!recorder->Open(adapter, w, h)) return nullptr;
    return recorder;
}
} // namespace moonsr
