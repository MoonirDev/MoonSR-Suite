#include "diag/hardware_video.h"
#include "diag/lossless_movie.h"
#include "core/log.h"
#include <vpl/mfxdispatcher.h>
#include <vpl/mfxvideo.h>
#include <algorithm>

namespace moonsr {
namespace {
// Full-resolution BGRA readback -> limited-range BT.601 NV12. Extend the
// last row/column at odd dimensions before averaging chroma in 2x2 blocks.
void FillNv12(const std::vector<uint8_t>& pixels, uint32_t w, uint32_t h, mfxFrameSurface1& surface) {
    auto& data = surface.Data;
    const uint32_t stride = (uint32_t(data.PitchHigh) << 16) | data.PitchLow;
    for (uint32_t y = 0; y < h; y += 2) {
        auto* uv = data.UV + (y / 2) * stride;
        for (uint32_t x = 0; x < w; x += 2) {
            int r = 0, g = 0, b = 0;
            for (uint32_t dy = 0; dy < 2; ++dy) {
                auto* luma = data.Y + (y + dy) * stride;
                const auto* row = pixels.data() + std::min(y + dy, h - 1) * w * 4;
                for (uint32_t dx = 0; dx < 2; ++dx) {
                    const auto* p = row + std::min(x + dx, w - 1) * 4;
                    b += p[0]; g += p[1]; r += p[2];
                    luma[x + dx] = static_cast<uint8_t>(16 + ((66*p[2] + 129*p[1] + 25*p[0] + 128) >> 8));
                }
            }
            uv[x] = static_cast<uint8_t>(128 + ((-38*r - 74*g + 112*b + 512) >> 10));
            uv[x + 1] = static_cast<uint8_t>(128 + ((112*r - 94*g - 18*b + 512) >> 10));
        }
    }
}

bool Check(mfxStatus status, const wchar_t* action) {
    if (status >= MFX_ERR_NONE && status != MFX_WRN_PARTIAL_ACCELERATION) return true;
    MSR_LOG_WARN(L"Quick Sync {} failed with status {}", action, static_cast<int>(status));
    return false;
}

class QuickSyncRecorder final : public HardwareVideo {
    mfxLoader loader_ = nullptr;
    mfxSession session_ = nullptr;
    bool initialized_ = false;
    mfxVideoParam params_{};
    std::vector<uint8_t> bytes_;
    mfxBitstream stream_{};
    LosslessMovie movie_;

    bool Filter(const char* name, mfxVariant value) {
        auto config = MFXCreateConfig(loader_);
        value.Version.Version = MFX_VARIANT_VERSION;
        return config && Check(MFXSetConfigFilterProperty(config, reinterpret_cast<const mfxU8*>(name), value), L"filter");
    }

public:
    const char* Name() const override { return "Intel Quick Sync H.264"; }
    ~QuickSyncRecorder() override {
        if (initialized_) MFXVideoENCODE_Close(session_);
        if (session_) MFXClose(session_);
        if (loader_) MFXUnload(loader_);
    }

    bool Open(IDXGIAdapter* adapter, uint32_t w, uint32_t h) {
        DXGI_ADAPTER_DESC desc{};
        if (FAILED(adapter->GetDesc(&desc)) || desc.VendorId != 0x8086) return false;
        loader_ = MFXLoad();
        if (!loader_) return false;
        // Do not silently move work to a different Intel GPU or a software implementation.
        mfxVariant v{};
        v.Type = MFX_VARIANT_TYPE_U32;
        v.Data.U32 = MFX_IMPL_TYPE_HARDWARE;
        if (!Filter("mfxImplDescription.Impl", v)) return false;
        v.Data.U32 = MFX_ACCEL_MODE_VIA_D3D11;
        if (!Filter("mfxImplDescription.AccelerationMode", v)) return false;
        v.Type = MFX_VARIANT_TYPE_PTR;
        v.Data.Ptr = &desc.AdapterLuid;
        if (!Filter("mfxExtendedDeviceId.DeviceLUID", v) ||
            !Check(MFXCreateSession(loader_, 0, &session_), L"session")) return false;

        params_.AsyncDepth = 1;
        params_.IOPattern = MFX_IOPATTERN_IN_SYSTEM_MEMORY;
        auto& enc = params_.mfx;
        enc.CodecId = MFX_CODEC_AVC;
        enc.TargetUsage = MFX_TARGETUSAGE_BALANCED;
        enc.RateControlMethod = MFX_RATECONTROL_CBR;
        enc.TargetKbps = static_cast<mfxU16>(std::clamp(w * h / 250u, 1500u, 40000u));
        enc.GopPicSize = 60;
        enc.GopRefDist = 1;
        auto& f = enc.FrameInfo;
        f.FourCC = MFX_FOURCC_NV12;
        f.ChromaFormat = MFX_CHROMAFORMAT_YUV420;
        f.PicStruct = MFX_PICSTRUCT_PROGRESSIVE;
        f.FrameRateExtN = 30;
        f.FrameRateExtD = 1;
        f.Width = static_cast<mfxU16>((w + 15) & ~15u);
        f.Height = static_cast<mfxU16>((h + 15) & ~15u);
        f.CropW = static_cast<mfxU16>((w + 1) & ~1u);
        f.CropH = static_cast<mfxU16>((h + 1) & ~1u);
        if (!Check(MFXVideoENCODE_Init(session_, &params_), L"init")) return false;
        initialized_ = true;
        if (!Check(MFXVideoENCODE_GetVideoParam(session_, &params_), L"parameters")) return false;
        bytes_.resize(std::max<size_t>(1024 * 1024, size_t(enc.BufferSizeInKB) * 1024 * std::max<mfxU16>(1, enc.BRCParamMultiplier)));
        stream_.Data = bytes_.data();
        stream_.MaxLength = static_cast<mfxU32>(bytes_.size());
        return enc.GopRefDist == 1;
    }

    bool Append(const std::filesystem::path& path, uint32_t w, uint32_t h,
                const std::vector<uint8_t>& bgra, uint32_t us) override {
        const auto& f = params_.mfx.FrameInfo;
        if (f.CropW != ((w + 1) & ~1u) || f.CropH != ((h + 1) & ~1u)) return false;
        mfxFrameSurface1* surface = nullptr;
        if (!Check(MFXMemory_GetSurfaceForEncode(session_, &surface), L"surface") || !surface) return false;
        auto* iface = surface->FrameInterface;
        if (!Check(iface->Map(surface, MFX_MAP_WRITE), L"map")) {
            iface->Release(surface);
            return false;
        }
        FillNv12(bgra, w, h, *surface);
        if (!Check(iface->Unmap(surface), L"unmap")) {
            iface->Release(surface);
            return false;
        }
        surface->Data.TimeStamp = (uint64_t(us) * 9) / 100;
        stream_.DataOffset = stream_.DataLength = 0;
        mfxSyncPoint sync = nullptr;
        const auto deadline = GetTickCount64() + 1500;
        mfxStatus status;
        do {
            status = MFXVideoENCODE_EncodeFrameAsync(session_, nullptr, surface, &stream_, &sync);
            if (status != MFX_WRN_DEVICE_BUSY) break;
            Sleep(1);
        } while (GetTickCount64() < deadline);
        iface->Release(surface);
        if (!Check(status, L"encode") || !sync) return false;
        status = MFXVideoCORE_SyncOperation(session_, sync, 1500);
        if (status != MFX_ERR_NONE || !stream_.DataLength) return false;
        return movie_.AppendAvc(path, f.CropW, f.CropH, stream_.Data + stream_.DataOffset, stream_.DataLength, us);
    }
    bool Finish(uint32_t us) override { return movie_.Finish(us); }
};
} // namespace

std::unique_ptr<HardwareVideo> OpenQuickSync(IDXGIAdapter* adapter, uint32_t w, uint32_t h) {
    auto recorder = std::make_unique<QuickSyncRecorder>();
    if (!recorder->Open(adapter, w, h)) return nullptr;
    return recorder;
}
} // namespace moonsr
