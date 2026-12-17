#pragma once
#include <algorithm>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>
#include <filesystem>
#include <vector>

namespace moonsr {
// Worker-thread only. Hold one sample until its actual duration is known,
// so skipped frames and pauses do not speed up playback.
class Mp4Writer {
    template<class T> using Ptr = Microsoft::WRL::ComPtr<T>;
    Ptr<IMFSinkWriter> writer_;
    Ptr<IMFSample> pending_;
    DWORD stream_ = 0;
    UINT32 width_ = 0, height_ = 0;
    LONGLONG start_ = 0;
    bool started_ = false;

    HRESULT Open(const std::filesystem::path& path) {
        Ptr<IMFAttributes> attrs;
        HRESULT hr = MFCreateAttributes(&attrs, 2);
        if (SUCCEEDED(hr)) hr = attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, FALSE);
        if (SUCCEEDED(hr)) hr = MFCreateSinkWriterFromURL(path.c_str(), nullptr, attrs.Get(), &writer_);
        auto type = [&](GUID format, Ptr<IMFMediaType>& t) {
            if (SUCCEEDED(hr)) hr = MFCreateMediaType(&t);
            if (SUCCEEDED(hr)) hr = t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            if (SUCCEEDED(hr)) hr = t->SetGUID(MF_MT_SUBTYPE, format);
            if (SUCCEEDED(hr)) hr = t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
            if (SUCCEEDED(hr)) hr = MFSetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, width_, height_);
            if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(t.Get(), MF_MT_FRAME_RATE, 30, 1);
            if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(t.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        };
        Ptr<IMFMediaType> out, in;
        type(MFVideoFormat_H264, out);
        if (SUCCEEDED(hr)) hr = out->SetUINT32(MF_MT_AVG_BITRATE, std::clamp(width_ * height_ * 4u, 1500000u, 40000000u));
        if (SUCCEEDED(hr)) hr = writer_->AddStream(out.Get(), &stream_);
        type(MFVideoFormat_RGB32, in);
        if (SUCCEEDED(hr)) hr = in->SetUINT32(MF_MT_DEFAULT_STRIDE, width_ * 4);
        if (SUCCEEDED(hr)) hr = writer_->SetInputMediaType(stream_, in.Get(), nullptr);
        if (SUCCEEDED(hr)) hr = writer_->BeginWriting();
        return hr;
    }

    HRESULT FlushSample(LONGLONG end) {
        if (!pending_) return S_OK;
        HRESULT hr = pending_->SetSampleDuration(std::max<LONGLONG>(1, end - start_));
        if (SUCCEEDED(hr)) hr = writer_->WriteSample(stream_, pending_.Get());
        pending_.Reset();
        return hr;
    }

public:
    HRESULT Append(const std::filesystem::path& path, UINT32 w, UINT32 h,
                   const std::vector<uint8_t>& pixels, uint32_t us) {
        HRESULT hr = S_OK;
        if (!writer_) {
            hr = MFStartup(MF_VERSION);
            if (FAILED(hr)) return hr;
            started_ = true;
            width_ = (w + 1) & ~1u;
            height_ = (h + 1) & ~1u;
            // Hardware MFTs can stall during initialization on multi-adapter systems.
            hr = Open(path);
            if (FAILED(hr)) return hr;
            us = 0;
        }
        if (width_ != ((w + 1) & ~1u) || height_ != ((h + 1) & ~1u)) return E_INVALIDARG;
        const LONGLONG time = us * 10LL;
        hr = FlushSample(time);
        if (FAILED(hr)) return hr;
        start_ = time;
        Ptr<IMFMediaBuffer> buffer;
        const DWORD bytes = width_ * height_ * 4;
        hr = MFCreateMemoryBuffer(bytes, &buffer);
        BYTE* dst = nullptr;
        if (SUCCEEDED(hr)) hr = buffer->Lock(&dst, nullptr, nullptr);
        if (FAILED(hr)) return hr;
        for (UINT32 y = 0; y < height_; ++y) {
            const auto* src = pixels.data() + std::min(y, h - 1) * w * 4;
            memcpy(dst, src, w * 4);
            if (width_ != w) memcpy(dst + w * 4, src + (w - 1) * 4, 4);
            dst += width_ * 4;
        }
        hr = buffer->Unlock();
        if (SUCCEEDED(hr)) hr = buffer->SetCurrentLength(bytes);
        Ptr<IMFSample> sample;
        if (SUCCEEDED(hr)) hr = MFCreateSample(&sample);
        if (SUCCEEDED(hr)) hr = sample->AddBuffer(buffer.Get());
        if (SUCCEEDED(hr)) hr = sample->SetSampleTime(time);
        if (SUCCEEDED(hr)) pending_ = std::move(sample);
        return hr;
    }

    HRESULT Finish(uint32_t us) {
        HRESULT hr = pending_ ? FlushSample(us * 10LL) : E_FAIL;
        if (SUCCEEDED(hr)) hr = writer_->Finalize();
        writer_.Reset();
        if (started_) MFShutdown();
        started_ = false;
        return hr;
    }
};
} // namespace moonsr
