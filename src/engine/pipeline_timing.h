#pragma once

#include "engine/engine.h"
#include "gpu/cross_adapter.h"

#include <d3d11_1.h>
#include <wrl/client.h>
#include <utility>

namespace moonsr {

// Remote wrappers execute synchronously on the engine thread. Bind the
// collector only for Engine::Run, leaving standalone bridges and tests alone.
class PipelineTiming {
    struct Samples {
        double sum = 0;
        unsigned count = 0;
        void Add(double ms) {
            if (ms >= 0) { sum += ms; ++count; }
        }
        double Take() {
            const double result = count ? sum / count : -1.0;
            *this = {};
            return result;
        }
    };
    struct Timer {
        Microsoft::WRL::ComPtr<ID3D11Query> range, start, finish;
        ID3D11Device* owner = nullptr;
        bool pending = false;
        Samples samples;

        bool Begin(GpuDevice& gpu) {
            auto* ctx = gpu.Context();
            auto* dev = gpu.Device();
            if (owner != dev) {
                *this = {};
                owner = dev;
                D3D11_QUERY_DESC desc{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
                if (FAILED(dev->CreateQuery(&desc, &range))) return false;
                desc.Query = D3D11_QUERY_TIMESTAMP;
                if (FAILED(dev->CreateQuery(&desc, &start)) || FAILED(dev->CreateQuery(&desc, &finish))) return false;
            }
            if (!finish) return false;
            if (pending) {
                D3D11_QUERY_DATA_TIMESTAMP_DISJOINT clock{};
                UINT64 a = 0, b = 0;
                constexpr UINT flags = D3D11_ASYNC_GETDATA_DONOTFLUSH;
                if (ctx->GetData(range.Get(), &clock, sizeof(clock), flags) != S_OK ||
                    ctx->GetData(start.Get(), &a, sizeof(a), flags) != S_OK ||
                    ctx->GetData(finish.Get(), &b, sizeof(b), flags) != S_OK) return false;
                if (!clock.Disjoint && clock.Frequency && b >= a)
                    samples.Add(1000.0 * static_cast<double>(b - a) / static_cast<double>(clock.Frequency));
            }
            ctx->Begin(range.Get());
            ctx->End(start.Get());
            return true;
        }
        void End(GpuDevice& gpu) {
            gpu.Context()->End(finish.Get());
            gpu.Context()->End(range.Get());
            pending = true;
        }
    };

    using Kind = FrameTransferTiming::Kind;
    struct Transfer {
        Timer clock;
        Kind kind = Kind::None;
        FrameTransferTiming Take() {
            return {std::exchange(kind, Kind::None), clock.samples.Take()};
        }
    };
    struct Stage {
        Timer process, prepare;
        Transfer input, output, analysis;
    };
    std::array<Stage, 5> stages_{};
    Timer shaders_;
    inline static thread_local PipelineTiming* current_ = nullptr;

public:
    PipelineTiming() { current_ = this; }
    ~PipelineTiming() { current_ = nullptr; }
    PipelineTiming(const PipelineTiming&) = delete;
    PipelineTiming& operator=(const PipelineTiming&) = delete;

    static void Reset() {
        if (!current_) return;
        current_->stages_ = {};
        current_->shaders_ = {};
    }
    void Publish(EngineStats& stats) {
        for (size_t i = 0; i < stages_.size(); ++i) {
            auto& s = stages_[i];
            stats.stageTimings[i] = {s.process.samples.Take(), s.prepare.samples.Take(),
                                     s.input.Take(), s.output.Take(), s.analysis.Take()};
        }
        stats.shaderGpuMs = shaders_.samples.Take();
    }

    enum class Pass { Neural, Prepare, Generate, Upscale, Shaders };
    class Span {
        GpuDevice& gpu_;
        Timer* timer_ = nullptr;
    public:
        Span(GpuDevice& gpu, Pass pass, bool enabled = true) : gpu_(gpu) {
            if (!current_ || !enabled) return;
            auto& stages = current_->stages_;
            auto& fg = stages[static_cast<size_t>(PipelineStage::FrameGeneration)];
            switch (pass) {
            case Pass::Neural: timer_ = &stages[static_cast<size_t>(PipelineStage::NeuralRendering)].process; break;
            case Pass::Prepare: timer_ = &fg.prepare; break;
            case Pass::Generate: timer_ = &fg.process; break;
            case Pass::Upscale: timer_ = &stages[static_cast<size_t>(PipelineStage::Upscaling)].process; break;
            case Pass::Shaders: timer_ = &current_->shaders_; break;
            }
            if (timer_ && !timer_->Begin(gpu_)) timer_ = nullptr;
        }
        Span(const Span&) = delete;
        void End() {
            if (timer_) timer_->End(gpu_);
            timer_ = nullptr;
        }
        ~Span() { End(); }
    };

    enum class Hop { Input, Output, Analysis };
    static ID3D11Texture2D* Copy(PipelineStage stage, Hop hop, GpuDevice& destination,
                                CrossAdapterLink* link, ID3D11Texture2D* frame, const RectI& rect,
                                std::wstring& error) {
        auto run = [&] { return link->Transfer(frame, rect, error); };
        if (!current_) return run();
        auto& s = current_->stages_[static_cast<size_t>(stage)];
        auto& t = hop == Hop::Input ? s.input : hop == Hop::Output ? s.output : s.analysis;
        // Unsupported copy clocks: show the receiving
        // GPU's observed wait, explicitly distinguished from copy-queue time.
        const bool timed = link->EnableTiming();
        const bool waiting = !timed && t.clock.Begin(destination);
        auto* result = run();
        if (waiting) t.clock.End(destination);
        if (result) {
            t.kind = !timed ? Kind::Wait : link->CpuStaging() ? Kind::Staging : Kind::Copy;
            if (timed) t.clock.samples.Add(link->TakeTransferMs());
        }
        return result;
    }
};
} // namespace moonsr
