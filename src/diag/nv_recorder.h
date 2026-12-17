#pragma once
#include "diag/third_party/nvEncodeAPI.h"
#include "diag/lossless_movie.h"
#include "diag/hardware_video.h"
#include "core/log.h"
#include <d3d11.h>
#include <wrl/client.h>
#include <algorithm>

namespace moonsr {
// One synchronous, zero-reorder NVENC session on the recorder worker.
// Never share the render thread's immediate context with the encoder.
class NvRecorder final : public HardwareVideo {
    HMODULE dll_ = nullptr;
    NV_ENCODE_API_FUNCTION_LIST api_{};
    Microsoft::WRL::ComPtr<ID3D11Device> device_;
    void* session_ = nullptr;
    NV_ENC_INPUT_PTR input_ = nullptr;
    NV_ENC_OUTPUT_PTR output_ = nullptr;
    NV_ENC_BUFFER_FORMAT format_{};
    uint32_t width_ = 0, height_ = 0, index_ = 0;
    LosslessMovie mux_;

    static bool Check(NVENCSTATUS result, const wchar_t* op) {
        if (result == NV_ENC_SUCCESS) return true;
        MSR_LOG_WARN(L"NVENC {} failed with status {}", op, static_cast<int>(result));
        return false;
    }

public:
    const char* Name() const override { return "NVIDIA NVENC H.264"; }
    NvRecorder() = default;
    NvRecorder(const NvRecorder&) = delete;
    NvRecorder& operator=(const NvRecorder&) = delete;
    ~NvRecorder() override {
        if (input_) api_.nvEncDestroyInputBuffer(session_, input_);
        if (output_) api_.nvEncDestroyBitstreamBuffer(session_, output_);
        if (session_) api_.nvEncDestroyEncoder(session_);
        if (dll_) FreeLibrary(dll_);
    }

    bool Open(IDXGIAdapter* adapter, uint32_t w, uint32_t h, bool lossless) {
        dll_ = LoadLibraryExW(L"nvEncodeAPI64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll_) return false;
        auto create = reinterpret_cast<decltype(&NvEncodeAPICreateInstance)>(
            GetProcAddress(dll_, "NvEncodeAPICreateInstance"));
        api_.version = NV_ENCODE_API_FUNCTION_LIST_VER;
        if (!create || !Check(create(&api_), L"API")) return false;
        if (FAILED(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                     D3D11_SDK_VERSION, &device_, nullptr, nullptr))) return false;
        NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS open{};
        open.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
        open.apiVersion = NVENCAPI_VERSION;
        open.device = device_.Get();
        open.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX;
        if (!Check(api_.nvEncOpenEncodeSessionEx(&open, &session_), L"session")) return false;
        width_ = lossless ? w : (w + 1) & ~1u;
        height_ = lossless ? h : (h + 1) & ~1u;
        format_ = lossless ? NV_ENC_BUFFER_FORMAT_YUV444 : NV_ENC_BUFFER_FORMAT_ARGB;
        NV_ENC_INITIALIZE_PARAMS init{};
        init.version = NV_ENC_INITIALIZE_PARAMS_VER;
        init.encodeGUID = NV_ENC_CODEC_H264_GUID;
        init.presetGUID = NV_ENC_PRESET_P2_GUID;
        init.tuningInfo = lossless ? NV_ENC_TUNING_INFO_LOSSLESS : NV_ENC_TUNING_INFO_LOW_LATENCY;
        init.encodeWidth = init.darWidth = width_;
        init.encodeHeight = init.darHeight = height_;
        init.frameRateNum = lossless ? 60 : 30;
        init.frameRateDen = 1;
        init.enablePTD = 1;
        NV_ENC_PRESET_CONFIG preset{};
        preset.version = NV_ENC_PRESET_CONFIG_VER;
        preset.presetCfg.version = NV_ENC_CONFIG_VER;
        if (!Check(api_.nvEncGetEncodePresetConfigEx(session_, init.encodeGUID, init.presetGUID,
                                                      init.tuningInfo, &preset), L"preset")) return false;
        auto& cfg = preset.presetCfg;
        init.encodeConfig = &cfg;
        cfg.gopLength = init.frameRateNum * 2;
        cfg.frameIntervalP = 1;
        cfg.rcParams.enableLookahead = 0;
        cfg.rcParams.zeroReorderDelay = 1;
        auto& avc = cfg.encodeCodecConfig.h264Config;
        avc.idrPeriod = cfg.gopLength;
        if (lossless) {
            cfg.profileGUID = NV_ENC_H264_PROFILE_HIGH_444_GUID;
            cfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CONSTQP;
            cfg.rcParams.constQP = {};
            avc.chromaFormatIDC = 3;
            avc.qpPrimeYZeroTransformBypassFlag = 1;
            auto& vui = avc.h264VUIParameters;
            vui.videoSignalTypePresentFlag = vui.videoFullRangeFlag = vui.colourDescriptionPresentFlag = 1;
            vui.videoFormat = NV_ENC_VUI_VIDEO_FORMAT_UNSPECIFIED;
            vui.colourPrimaries = NV_ENC_VUI_COLOR_PRIMARIES_BT709;
            vui.transferCharacteristics = NV_ENC_VUI_TRANSFER_CHARACTERISTIC_SRGB;
            vui.colourMatrix = NV_ENC_VUI_MATRIX_COEFFS_RGB;
        } else {
            cfg.profileGUID = NV_ENC_H264_PROFILE_HIGH_GUID;
            cfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CBR;
            cfg.rcParams.averageBitRate = std::clamp(w * h * 4u, 1500000u, 40000000u);
        }
        if (!Check(api_.nvEncInitializeEncoder(session_, &init), L"initialize")) return false;
        NV_ENC_CREATE_INPUT_BUFFER in{};
        in.version = NV_ENC_CREATE_INPUT_BUFFER_VER;
        in.width = width_;
        in.height = height_;
        in.bufferFmt = format_;
        if (!Check(api_.nvEncCreateInputBuffer(session_, &in), L"input")) return false;
        input_ = in.inputBuffer;
        NV_ENC_CREATE_BITSTREAM_BUFFER out{};
        out.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
        if (!Check(api_.nvEncCreateBitstreamBuffer(session_, &out), L"bitstream")) return false;
        output_ = out.bitstreamBuffer;
        return true;
    }

    bool Append(const std::filesystem::path& path, uint32_t w, uint32_t h,
                const std::vector<uint8_t>& pixels, uint32_t us) override {
        const bool rgb = format_ == NV_ENC_BUFFER_FORMAT_YUV444;
        if (width_ != (rgb ? w : (w + 1) & ~1u) || height_ != (rgb ? h : (h + 1) & ~1u)) return false;
        NV_ENC_LOCK_INPUT_BUFFER lock{};
        lock.version = NV_ENC_LOCK_INPUT_BUFFER_VER;
        lock.inputBuffer = input_;
        if (!Check(api_.nvEncLockInputBuffer(session_, &lock), L"lock input")) return false;
        auto* dst = static_cast<uint8_t*>(lock.bufferDataPtr);
        for (uint32_t y = 0; y < height_; ++y, dst += lock.pitch) {
            const auto* src = pixels.data() + std::min(y, h - 1) * w * 4;
            if (rgb) {
                // Identity matrix AVC uses G, B, R planes to avoid any color conversion.
                auto* b = dst + lock.pitch * height_;
                auto* r = b + lock.pitch * height_;
                for (uint32_t x = 0; x < w; ++x) {
                    dst[x] = src[4*x+1];
                    b[x] = src[4*x];
                    r[x] = src[4*x+2];
                }
            } else {
                memcpy(dst, src, w * 4);
                if (width_ != w) memcpy(dst + w * 4, src + w * 4 - 4, 4);
            }
        }
        if (!Check(api_.nvEncUnlockInputBuffer(session_, input_), L"unlock input")) return false;
        NV_ENC_PIC_PARAMS pic{};
        pic.version = NV_ENC_PIC_PARAMS_VER;
        pic.inputBuffer = input_;
        pic.inputWidth = width_;
        pic.inputHeight = height_;
        pic.inputPitch = lock.pitch;
        pic.bufferFmt = format_;
        pic.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
        pic.outputBitstream = output_;
        pic.frameIdx = index_++;
        pic.inputTimeStamp = us;
        if (!pic.frameIdx) pic.encodePicFlags = NV_ENC_PIC_FLAG_OUTPUT_SPSPPS | NV_ENC_PIC_FLAG_FORCEIDR;
        if (!Check(api_.nvEncEncodePicture(session_, &pic), L"encode")) return false;
        NV_ENC_LOCK_BITSTREAM bits{};
        bits.version = NV_ENC_LOCK_BITSTREAM_VER;
        bits.outputBitstream = output_;
        if (!Check(api_.nvEncLockBitstream(session_, &bits), L"lock output")) return false;
        const bool ok = mux_.AppendAvc(path, width_, height_, static_cast<const uint8_t*>(bits.bitstreamBufferPtr),
                                       bits.bitstreamSizeInBytes, us);
        return Check(api_.nvEncUnlockBitstream(session_, output_), L"unlock output") && ok;
    }

    bool Finish(uint32_t us) override { return mux_.Finish(us); }
};
} // namespace moonsr
