#include "engine/cost_benchmark.h"

#include "core/log.h"
#include "engine/cost_features.h"
#include "engine/gpu_priority.h"
#include "upscale/scale_pass.h"

#include <objbase.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cwctype>
#include <deque>
#include <format>
#include <map>
#include <mutex>
#include <thread>

namespace moonsr {
namespace {

using Microsoft::WRL::ComPtr;

constexpr double kTimeLimitMs = 60000.0;   // the whole test; features that do not fit are listed as not measured
constexpr double kFirstWarmUpMs = 700.0;   // clock ramp of an idle GPU
constexpr double kWarmUpMs = 120.0;
constexpr double kMeasureMs = 260.0;
constexpr double kSustainedMs = 420.0;
constexpr size_t kMinSamples = 24;         // unless one iteration is so slow that kMaxMeasureMs is reached first
constexpr double kMaxMeasureMs = 1200.0;
constexpr uint32_t kMaxBatch = 32;
constexpr uint32_t kMaxDiscarded = 20;
constexpr int kFrames = 4;                 // test pictures, shown 0 1 2 3 2 1 ...

double SinceMs(int64_t start) { return QpcToMs(QpcNow() - start); }

// The pattern: value noise at six scales, hard edges, thin lines and a brightness ramp. Tiled from 1024 x 1024.
std::vector<uint32_t> PatternTile() {
    constexpr uint32_t n = 1024;
    auto hash = [](uint32_t a, uint32_t b, uint32_t o) {
        uint32_t k = a * 0x9E3779B1u ^ b * 0x85EBCA77u ^ o * 0xC2B2AE3Du;
        k ^= k >> 15;
        k *= 0x2C1B3C6Du;
        k ^= k >> 13;
        return static_cast<float>(k & 0xFFFF) / 65535.0f;
    };
    std::vector<uint32_t> tile(static_cast<size_t>(n) * n);
    for (uint32_t y = 0; y < n; ++y) {
        for (uint32_t x = 0; x < n; ++x) {
            float v = 0.0f, amp = 0.4f;
            for (uint32_t o = 0; o < 6; ++o) {
                const uint32_t cell = 64u >> o, cells = n / cell;
                const uint32_t ix = x / cell, iy = y / cell, jx = (ix + 1) % cells, jy = (iy + 1) % cells;
                const float tx = static_cast<float>(x % cell) / static_cast<float>(cell);
                const float ty = static_cast<float>(y % cell) / static_cast<float>(cell);
                const float top = hash(ix, iy, o) + (hash(jx, iy, o) - hash(ix, iy, o)) * tx;
                const float bottom = hash(ix, jy, o) + (hash(jx, jy, o) - hash(ix, jy, o)) * tx;
                v += amp * (top + (bottom - top) * ty);
                amp *= 0.6f;
            }
            const float block = hash(x / 128, y / 96, 9);
            if (block > 0.72f) v = v * 0.5f + 0.45f * block;                              // flat, hard-edged surfaces
            if (block < 0.12f && ((x + y / 3) % 24) < 2) v = 0.95f;                       // thin slanted lines
            if (block > 0.4f && block < 0.46f && (x % 8) < 1) v *= 0.4f;                  // fine vertical lines
            const uint32_t c = static_cast<uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f);
            const uint32_t tint = static_cast<uint32_t>(hash(x / 256, y / 256, 5) * 60.0f);
            tile[static_cast<size_t>(y) * n + x] =
                0xFF000000u | (c * (195 + tint) / 255) << 16 | (c * 220 / 255) << 8 | (c * (255 - tint) / 255);
        }
    }
    return tile;
}

// Background and six objects move differently; a bar at the bottom stands still like a game's HUD.
void FillFrame(const std::vector<uint32_t>& tile, Size size, int k, std::vector<uint32_t>& out) {
    constexpr uint32_t mask = 1023;
    out.resize(static_cast<size_t>(size.width) * size.height);
    for (uint32_t y = 0; y < size.height; ++y) {
        const uint32_t* row = &tile[static_cast<size_t>((y + 2u * k) & mask) << 10];
        uint32_t* dst = &out[static_cast<size_t>(y) * size.width];
        for (uint32_t x = 0; x < size.width; ++x) dst[x] = row[(x + 7u * k) & mask];
    }
    const uint32_t ow = size.width / 8, oh = size.height / 5;
    for (uint32_t o = 0; o < 6; ++o) {
        const int dir = (o & 1) ? 1 : -1;
        const uint32_t px = static_cast<uint32_t>(static_cast<int>(size.width / 14 + (o % 3) * size.width * 3 / 10) + dir * k * static_cast<int>(3 + o) + 32);
        const uint32_t py = static_cast<uint32_t>(static_cast<int>(size.height / 10 + (o / 3) * size.height * 2 / 5) + (dir > 0 ? k * 4 : 0));
        for (uint32_t y = 0; y < oh && py + y < size.height; ++y)
            for (uint32_t x = 0; x < ow && px + x < size.width; ++x)
                out[static_cast<size_t>(py + y) * size.width + px + x] =
                    tile[(static_cast<size_t>((y + 311 * o) & mask) << 10) + ((x + 97 * o) & mask)];
    }
    for (uint32_t y = size.height - size.height / 16; y < size.height - size.height / 32; ++y)
        for (uint32_t x = size.width / 4; x < size.width / 2; ++x)
            out[static_cast<size_t>(y) * size.width + x] = ((x / 6 + y / 8) & 1) ? 0xFFF0F0F0u : 0xFF202020u;
}

int FrameOf(uint64_t index) {
    constexpr int seq[] = {0, 1, 2, 3, 2, 1};
    return seq[index % std::size(seq)];
}

CostTiming Reduce(std::vector<double>& v) {
    CostTiming t;
    if (v.empty()) return t;
    std::sort(v.begin(), v.end());
    t.ms = v[v.size() / 2];
    t.p95Ms = v[std::min(v.size() - 1, static_cast<size_t>(std::ceil(0.95 * static_cast<double>(v.size()))) - 1)];
    t.samples = static_cast<uint32_t>(v.size());
    return t;
}

std::wstring SizeText(Size s) { return std::format(L"{}x{}", s.width, s.height); }

} // namespace

// ---------------------------------------------------------------------------------------------------------------------

struct CostBenchmark::Impl final : CostRun {
    std::thread thread;
    std::atomic<bool> cancel{false}, running{false};
    mutable std::mutex mutex; // guards progress
    CostProgress progress;

    // Test thread only.
    CostRequest request;
    const CostFeature* feature = nullptr;
    int64_t started = 0;
    bool warm = false, timeUp = false;
    std::wstring fail;
    std::unique_ptr<GpuDevice> device, mainDevice;
    ComPtr<ID3D11Texture2D> frames[kFrames], mainFrames[kFrames];
    ComPtr<ID3D11Texture2D> scaled[2];
    ComPtr<ID3D11ShaderResourceView> scaledSrv[2];
    struct TargetEntry {
        Size size;
        bool onMain = false;
        ComPtr<ID3D11RenderTargetView> rtv;
    };
    std::deque<TargetEntry> targets;

    // ------------------------------------------------------------------------------------------------------ CostRun

    GpuDevice& Device() override { return *device; }
    GpuDevice* MainDevice() override { return mainDevice.get(); }
    const CostRequest& Request() const override { return request; }
    bool Cancelled() const override { return cancel || timeUp; }
    ID3D11Texture2D* Frame(uint64_t i) override { return frames[FrameOf(i)].Get(); }
    ID3D11Texture2D* MainFrame(uint64_t i) override { return mainDevice ? mainFrames[FrameOf(i)].Get() : Frame(i); }
    ID3D11ShaderResourceView* Scaled(uint64_t i) override { return EnsureScaled() ? scaledSrv[i & 1].Get() : nullptr; }
    RectI FrameRect() const override {
        return {0, 0, static_cast<int32_t>(request.from.width), static_cast<int32_t>(request.from.height)};
    }
    RectI Content() const override { return ScalePass::ComputeDestRect(request.from, request.to, FitMode::Fit); }
    const std::wstring& Fail() const override { return fail; }

    ComPtr<ID3D11Texture2D> MakeTexture(GpuDevice& g, Size size, const uint32_t* data) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = size.width;
        d.Height = size.height;
        d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        D3D11_SUBRESOURCE_DATA s{data, size.width * 4, 0};
        ComPtr<ID3D11Texture2D> t;
        const HRESULT hr = g.Device()->CreateTexture2D(&d, data ? &s : nullptr, &t);
        if (FAILED(hr)) fail = L"There is not enough GPU memory for this resolution (" + HrToString(hr) + L").";
        return t;
    }

    ID3D11RenderTargetView* Target(Size size, bool onMain) override {
        onMain = onMain && mainDevice;
        for (const TargetEntry& t : targets)
            if (t.size == size && t.onMain == onMain) return t.rtv.Get();
        GpuDevice& g = onMain ? *mainDevice : *device;
        const ComPtr<ID3D11Texture2D> tex = MakeTexture(g, size, nullptr);
        TargetEntry t{size, onMain, nullptr};
        if (!tex || FAILED(g.Device()->CreateRenderTargetView(tex.Get(), nullptr, &t.rtv))) return nullptr;
        targets.push_back(t);
        return targets.back().rtv.Get();
    }

    bool EnsureScaled() {
        if (scaledSrv[1]) return true;
        std::wstring error;
        const auto scale = ScalePass::Create(*device, error);
        if (!scale) { fail = error; return false; }
        ScaleSettings s;
        s.scaler = ScalerKind::Bilinear;
        for (int i = 0; i < 2; ++i) {
            scaled[i] = MakeTexture(*device, request.to, nullptr);
            ComPtr<ID3D11RenderTargetView> rtv;
            if (!scaled[i] || FAILED(device->Device()->CreateRenderTargetView(scaled[i].Get(), nullptr, &rtv)) ||
                FAILED(device->Device()->CreateShaderResourceView(scaled[i].Get(), nullptr, &scaledSrv[i])) ||
                !scale->Render(frames[i].Get(), FrameRect(), rtv.Get(), request.to, s)) {
                scaledSrv[1].Reset();
                return false;
            }
        }
        return true;
    }

    // ------------------------------------------------------------------------------------------------------- timing

    bool CheckTime() {
        if (SinceMs(started) > kTimeLimitMs) timeUp = true;
        return !Cancelled();
    }

    template <class T>
    bool WaitFor(GpuDevice& g, ID3D11Query* q, T* out) {
        const int64_t t0 = QpcNow();
        for (uint32_t spins = 0;; ++spins) {
            const HRESULT hr = g.Context()->GetData(q, out, sizeof(T), spins ? D3D11_ASYNC_GETDATA_DONOTFLUSH : 0);
            if (hr == S_OK) return true;
            if (FAILED(hr) || SinceMs(t0) > 4000.0) {
                fail = L"The GPU stopped responding to this measurement.";
                return false;
            }
            if (spins < 64) YieldProcessor();
            else SwitchToThread();
        }
    }

    ComPtr<ID3D11Query> Query(GpuDevice& g, D3D11_QUERY type) {
        const D3D11_QUERY_DESC d{type, 0};
        ComPtr<ID3D11Query> q;
        if (FAILED(g.Device()->CreateQuery(&d, &q))) fail = L"The GPU does not support timing queries.";
        return q;
    }

    std::vector<CostTiming> Time(const std::vector<std::function<bool()>>& sections) override {
        fail.clear();
        if (!CheckTime()) return {};
        ID3D11DeviceContext* ctx = device->Context();
        const size_t k = sections.size();
        auto iteration = [&] {
            for (const auto& s : sections)
                if (!s()) return false;
            return true;
        };
        auto failed = [&]() -> std::vector<CostTiming> {
            if (fail.empty() && !cancel) fail = L"A step of this feature failed on this GPU.";
            return {};
        };

        // Warm-up; its last part also says how long one iteration takes.
        const ComPtr<ID3D11Query> event = Query(*device, D3D11_QUERY_EVENT);
        if (!event) return failed();
        const double warmMs = warm ? kWarmUpMs : kFirstWarmUpMs;
        const int64_t w0 = QpcNow();
        double perIteration = 1.0;
        for (int rounds = 0; rounds < 3 || SinceMs(w0) < warmMs; ++rounds) {
            const int64_t r0 = QpcNow();
            for (int i = 0; i < 4; ++i)
                if (!iteration()) return failed();
            ctx->End(event.Get());
            ctx->Flush();
            BOOL done = FALSE;
            if (!WaitFor(*device, event.Get(), &done)) return failed();
            perIteration = std::max(0.01, SinceMs(r0) / 4.0);
            if (!CheckTime()) return {};
        }
        warm = true;

        // Batches of about 25 ms, two in flight, so the GPU never falls idle between them.
        const uint32_t batch = std::clamp<uint32_t>(static_cast<uint32_t>(25.0 / perIteration), 1, kMaxBatch);
        struct Set {
            ComPtr<ID3D11Query> disjoint;
            std::vector<ComPtr<ID3D11Query>> stamps;
        };
        Set sets[2];
        for (Set& s : sets) {
            s.disjoint = Query(*device, D3D11_QUERY_TIMESTAMP_DISJOINT);
            for (size_t i = 0; i < batch * (k + 1); ++i) s.stamps.push_back(Query(*device, D3D11_QUERY_TIMESTAMP));
            if (!s.disjoint || !s.stamps.back()) return failed();
        }
        auto submit = [&](Set& s) {
            ctx->Begin(s.disjoint.Get());
            bool ok = true;
            for (uint32_t i = 0; ok && i < batch; ++i) {
                ctx->End(s.stamps[i * (k + 1)].Get());
                for (size_t j = 0; ok && j < k; ++j) {
                    ok = sections[j]();
                    ctx->End(s.stamps[i * (k + 1) + j + 1].Get());
                }
            }
            ctx->End(s.disjoint.Get());
            ctx->Flush();
            return ok;
        };
        std::vector<std::vector<double>> samples(k);
        uint32_t discarded = 0;
        const int64_t m0 = QpcNow();
        if (!submit(sets[0])) return failed();
        for (int cur = 0;; cur ^= 1) {
            const bool more = SinceMs(m0) < kMeasureMs || (samples[0].size() + batch < kMinSamples && SinceMs(m0) < kMaxMeasureMs);
            if (more && !submit(sets[cur ^ 1])) return failed();
            Set& s = sets[cur];
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
            if (!WaitFor(*device, s.disjoint.Get(), &dj)) return failed();
            bool ok = !dj.Disjoint && dj.Frequency > 0;
            std::vector<UINT64> t(batch * (k + 1));
            for (size_t i = 0; ok && i < t.size(); ++i) {
                if (!WaitFor(*device, s.stamps[i].Get(), &t[i])) return failed();
                if (i % (k + 1) && t[i] < t[i - 1]) ok = false;
            }
            if (ok) {
                for (uint32_t i = 0; i < batch; ++i)
                    for (size_t j = 0; j < k; ++j)
                        samples[j].push_back(static_cast<double>(t[i * (k + 1) + j + 1] - t[i * (k + 1) + j]) * 1000.0 /
                                             static_cast<double>(dj.Frequency));
            } else {
                ++discarded;
                std::lock_guard lock(mutex);
                ++progress.discardedIntervals;
            }
            if (!CheckTime()) return {};
            if (!more) break;
            if (discarded > kMaxDiscarded) break;
        }
        if (samples[0].empty()) {
            fail = L"The GPU kept changing its clock, so nothing could be measured. Try again.";
            return {};
        }
        std::vector<CostTiming> out;
        for (auto& v : samples) out.push_back(Reduce(v));
        return out;
    }

    // Another program's burst on the GPU shows as two halves that disagree: measured once more, the faster run counts.
    CostTiming Sustained(GpuDevice& waitOn, const std::function<bool()>& step) override {
        bool steady = true;
        const CostTiming first = SustainedOnce(waitOn, step, steady);
        if (!first || steady || !CheckTime()) return first;
        const CostTiming second = SustainedOnce(waitOn, step, steady);
        return second && second.ms < first.ms ? second : first;
    }

    CostTiming SustainedOnce(GpuDevice& waitOn, const std::function<bool()>& step, bool& steady) {
        steady = true;
        fail.clear();
        if (!CheckTime()) return {};
        constexpr int lag = 2;
        ComPtr<ID3D11Query> ring[lag];
        for (auto& q : ring) {
            q = Query(waitOn, D3D11_QUERY_EVENT);
            if (!q) return {};
        }
        const double warmMs = warm ? kWarmUpMs * 1.5 : kFirstWarmUpMs;
        std::vector<double> gaps;
        int64_t last = 0, t0 = QpcNow(), measure = 0;
        uint64_t n = 0, measured = 0;
        for (;; ++n) {
            if (n >= lag) {
                BOOL done = FALSE;
                if (!WaitFor(waitOn, ring[n % lag].Get(), &done)) return {};
                const int64_t now = QpcNow();
                if (measure) {
                    gaps.push_back(QpcToMs(now - last));
                    ++measured;
                } else if (QpcToMs(now - t0) >= warmMs && n >= lag + 4) {
                    measure = now;
                }
                last = now;
                const double ms = measure ? QpcToMs(now - measure) : 0.0;
                if ((ms >= kSustainedMs && measured >= 8) || ms >= kMaxMeasureMs) break;
            }
            if (!CheckTime()) return {};
            if (!step()) {
                if (fail.empty() && !cancel) fail = L"A step of this feature failed on this GPU.";
                return {};
            }
            waitOn.Context()->End(ring[n % lag].Get());
            waitOn.Context()->Flush();
        }
        for (uint64_t i = n + 1; i < n + lag; ++i) { // the step still in flight
            BOOL done = FALSE;
            WaitFor(waitOn, ring[i % lag].Get(), &done);
        }
        warm = true;
        const size_t half = gaps.size() / 2;
        if (half >= 4) {
            double a = 0.0, b = 0.0;
            for (size_t i = 0; i < half; ++i) {
                a += gaps[i];
                b += gaps[half + i];
            }
            steady = std::max(a, b) < std::min(a, b) * 1.1;
        }
        CostTiming t = Reduce(gaps);
        // The mean rate, not the median gap: completions come in pairs when the CPU sees two at once.
        if (measured) t.ms = QpcToMs(last - measure) / static_cast<double>(measured);
        return t;
    }

    // ------------------------------------------------------------------------------------------------------ results

    void Push(CostResult r) {
        r.featureId = feature->info.id;
        r.group = feature->info.group;
        std::lock_guard lock(mutex);
        progress.results.push_back(std::move(r));
    }
    void Add(const std::wstring& name, const CostTiming& t, const std::wstring& info, double perDisplayed, double fps) override {
        if (cancel) return;
        CostResult r;
        r.name = name;
        r.info = info;
        r.ms = t.ms;
        r.p95Ms = t.p95Ms;
        r.samples = t.samples;
        r.perDisplayedFrame = perDisplayed;
        r.framesPerSecond = fps;
        if (!t) {
            r.info.clear();
            r.reason = timeUp ? L"Not measured: the time limit was reached."
                              : fail.empty() ? L"Not measured." : L"Not measured: " + fail;
        }
        MSR_LOG_INFO(L"Performance test: {}: {:.4f} ms (p95 {:.4f}, {} samples) {}", name, r.ms, r.p95Ms, r.samples, r.reason);
        Push(std::move(r));
    }
    void AddReason(const std::wstring& name, const std::wstring& reason) override {
        if (cancel) return;
        CostResult r;
        r.name = name;
        r.reason = reason;
        Push(std::move(r));
    }
    void Summary(const std::wstring& sentence) override {
        std::lock_guard lock(mutex);
        progress.summary.push_back(sentence);
    }

    // ------------------------------------------------------------------------------------------------------ test thread

    bool Prepare(std::wstring& error) {
        device = GpuDevice::Create(&request.gpu, error);
        if (!device) return false;
        {
            std::lock_guard lock(mutex);
            progress.gpuName = device->Info().name;
        }
        if (!LuidIsZero(request.mainGpu) && !LuidEqual(request.mainGpu, request.gpu)) {
            mainDevice = GpuDevice::Create(&request.mainGpu, error);
            if (!mainDevice) return false;
        }
        wchar_t value[16]{};
        const DWORD len = GetEnvironmentVariableW(L"MOONSR_GPU_PRIORITY", value, 16);
        if (!len || len >= 16 || _wcsicmp(value, L"normal") != 0) { // the same rule as the engine
            RaiseGpuPriority(device->Device());
            if (mainDevice) RaiseGpuPriority(mainDevice->Device());
        }
        const std::vector<uint32_t> tile = PatternTile();
        std::vector<uint32_t> px;
        for (int k = 0; k < kFrames; ++k) {
            if (cancel) return true;
            FillFrame(tile, request.from, k, px);
            frames[k] = MakeTexture(*device, request.from, px.data());
            if (mainDevice) mainFrames[k] = MakeTexture(*mainDevice, request.from, px.data());
            if (!frames[k] || (mainDevice && !mainFrames[k])) {
                error = fail;
                return false;
            }
        }
        return true;
    }

    void Release() {
        targets.clear();
        for (auto& s : scaledSrv) s.Reset();
        for (auto& t : scaled) t.Reset();
        for (auto& t : frames) t.Reset();
        for (auto& t : mainFrames) t.Reset();
        for (auto* d : {&device, &mainDevice}) {
            if (*d) {
                (*d)->Context()->ClearState();
                (*d)->Context()->Flush();
            }
            d->reset();
        }
    }

    void Main() {
        const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        started = QpcNow();
        std::wstring error;
        try {
            if (Prepare(error)) {
                std::vector<const CostFeature*> list;
                for (const CostFeature& f : CostFeatureRegistry())
                    if (request.group.empty() || f.info.group == request.group) list.push_back(&f);
                for (size_t i = 0; i < list.size() && !cancel; ++i) {
                    feature = list[i];
                    {
                        std::lock_guard lock(mutex);
                        progress.fraction = static_cast<double>(i) / static_cast<double>(list.size());
                        progress.current = feature->info.name;
                    }
                    fail.clear();
                    const std::wstring reason = feature->unavailable ? feature->unavailable(request, device->Info()) : std::wstring();
                    if (!reason.empty()) AddReason(feature->info.name, reason);
                    else if (timeUp) AddReason(feature->info.name, L"Not measured: the time limit was reached.");
                    else feature->run(*this);
                    // Let go of what the feature bound, so that one feature cannot influence the next.
                    device->Context()->ClearState();
                    if (mainDevice) mainDevice->Context()->ClearState();
                    const HRESULT lost = device->DeviceStatus();
                    if (lost != S_OK) {
                        error = L"The GPU driver reset during the test (" + HrToString(lost) + L"). The results so far are kept.";
                        break;
                    }
                }
            }
        } catch (const std::exception& e) {
            error = L"The test stopped unexpectedly: " + std::wstring(e.what(), e.what() + strlen(e.what()));
        }
        Release();
        if (!error.empty()) MSR_LOG_ERROR(L"Performance test: {}", error);
        {
            std::lock_guard lock(mutex);
            progress.error = error;
            progress.cancelled = cancel;
            progress.finished = true;
            progress.running = false;
            progress.fraction = cancel ? progress.fraction : 1.0;
            progress.current.clear();
            progress.seconds = SinceMs(started) / 1000.0;
            MSR_LOG_INFO(L"Performance test {} after {:.1f} s, {} results", cancel ? L"cancelled" : L"finished",
                         progress.seconds, progress.results.size());
        }
        if (SUCCEEDED(co)) CoUninitialize();
        running = false;
    }
};

// ---------------------------------------------------------------------------------------------------------------------

CostBenchmark::CostBenchmark() : impl_(std::make_unique<Impl>()) {}
CostBenchmark::~CostBenchmark() {
    Cancel();
    Wait();
}

bool CostBenchmark::Start(const CostRequest& request, std::wstring& error) {
    if (impl_->running) { error = L"A test is already running."; return false; }
    auto sizeOk = [](Size s) { return s.width >= 160 && s.height >= 120 && s.width <= 7680 && s.height <= 4320; };
    if (!sizeOk(request.from) || !sizeOk(request.to)) { error = L"Choose a resolution between 160x120 and 7680x4320."; return false; }
    if (!(request.flowScale >= 0.25f && request.flowScale <= 1.0f)) { error = L"The flow scale must be between 25% and 100%."; return false; }
    if (LuidIsZero(request.gpu)) { error = L"Choose a GPU."; return false; }
    if (!request.group.empty()) {
        const auto groups = CostGroups();
        if (std::find(groups.begin(), groups.end(), request.group) == groups.end()) { error = L"Unknown test group."; return false; }
    }
    Wait();
    impl_->request = request;
    impl_->cancel = false;
    impl_->warm = impl_->timeUp = false;
    impl_->fail.clear();
    {
        std::lock_guard lock(impl_->mutex);
        impl_->progress = {};
        impl_->progress.running = true;
        impl_->progress.current = L"Preparing";
    }
    impl_->running = true;
    try {
        impl_->thread = std::thread([i = impl_.get()] { i->Main(); });
    } catch (const std::exception&) {
        impl_->running = false;
        std::lock_guard lock(impl_->mutex);
        impl_->progress = {};
        error = L"The test could not be started.";
        return false;
    }
    return true;
}

void CostBenchmark::Cancel() { impl_->cancel = true; }
void CostBenchmark::Wait() {
    if (impl_->thread.joinable()) impl_->thread.join();
}
bool CostBenchmark::Running() const { return impl_->running; }
CostProgress CostBenchmark::Progress() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->progress;
}

// ---------------------------------------------------------------------------------------------------------------------

std::vector<CostFeatureInfo> CostFeatures() {
    std::vector<CostFeatureInfo> out;
    for (const CostFeature& f : CostFeatureRegistry()) out.push_back(f.info);
    return out;
}

std::vector<std::wstring> CostGroups() {
    std::vector<std::wstring> out;
    for (const CostFeature& f : CostFeatureRegistry())
        if (std::find(out.begin(), out.end(), f.info.group) == out.end()) out.push_back(f.info.group);
    return out;
}

std::wstring CostUnavailable(const std::wstring& id, const CostRequest& request, const AdapterInfo& gpu) {
    for (const CostFeature& f : CostFeatureRegistry())
        if (f.info.id == id) return f.unavailable ? f.unavailable(request, gpu) : std::wstring();
    return L"Unknown feature.";
}

double CostPercent(double ms, double targetFps, double perDisplayedFrame) { return ms * targetFps * perDisplayedFrame / 10.0; }

std::wstring CostCsv(const CostRequest& request, const CostProgress& p, double targetFps) {
    auto quoted = [](const std::wstring& s) {
        std::wstring out = L"\"";
        for (const wchar_t c : s) out += c == L'"' ? std::wstring(L"\"\"") : std::wstring(1, c);
        return out + L"\"";
    };
    std::wstring csv = L"gpu,game_resolution,output_resolution,flow_scale_percent,target_fps,group,feature,ms_median,ms_p95,"
                       L"samples,runs_per_displayed_frame,gpu_share_percent,generated_fps_max,note\r\n";
    for (const CostResult& r : p.results) {
        csv += std::format(L"{},{},{},{:.0f},{:.0f},{},{},", quoted(p.gpuName), SizeText(request.from), SizeText(request.to),
                           request.flowScale * 100.0f, targetFps, quoted(r.group), quoted(r.name));
        if (r.reason.empty()) {
            csv += std::format(L"{:.4f},{:.4f},{},{:g},{:.2f},{},{}\r\n", r.ms, r.p95Ms, r.samples, r.perDisplayedFrame,
                               CostPercent(r.ms, targetFps, r.perDisplayedFrame),
                               r.framesPerSecond > 0 ? std::format(L"{:.1f}", r.framesPerSecond) : std::wstring(), quoted(r.info));
        } else {
            csv += L",,,,,," + quoted(r.reason) + L"\r\n";
        }
    }
    return csv;
}

std::wstring CostText(const CostRequest& request, const CostProgress& p, double targetFps) {
    std::wstring t = std::format(L"MoonSR performance test\r\n{}, {} to {}, flow scale {:.0f}%, share of the GPU at {:.0f} fps\r\n", p.gpuName,
                                 SizeText(request.from), SizeText(request.to), request.flowScale * 100.0f, targetFps);
    std::wstring group;
    for (const CostResult& r : p.results) {
        if (r.group != group) t += L"\r\n" + r.group + L"\r\n";
        group = r.group;
        t += L"  " + r.name + L": ";
        t += r.reason.empty() ? std::format(L"{:.2f} ms, {:.1f}%", r.ms, CostPercent(r.ms, targetFps, r.perDisplayedFrame)) : r.reason;
        if (r.reason.empty() && !r.info.empty()) t += L" (" + r.info + L")";
        t += L"\r\n";
    }
    if (!p.summary.empty()) t += L"\r\n";
    for (const auto& s : p.summary) t += s + L"\r\n";
    return t;
}

} // namespace moonsr
