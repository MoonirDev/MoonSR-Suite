// Anti-aliasing: spatial tier (T1) and the experimental Temporal resolve.
//
// An edge mask detects luminance steps. The spatial resolve walks the edge runs and blends each end pixel
// towards the neighbour across the strongest edge.
// Temporal adds a resolve (aa_temporal_ps.hlsl) that reprojects the previous resolved frame with a cell motion field,
// clamps it to the current five-tap cross and blends. It runs only on real frames with a local field; otherwise the pass
// writes the spatial result and reports why.
//
// The filter is written from the published descriptions of MLAA (Reshetov, Intel, 2009) and SMAA (Jimenez et al.,
// 2011); no third-party shader code was copied. A tiny compute pass samples a 128x128 grid and counts long, slanted,
// hard steps; the counters reach the CPU a few frames later through a staging ring and drive the Home status. That
// figure is a hard-edge density, not a quality score, and it never changes the strength (KNOWN_ISSUES.md).
//
// Threading: pipeline thread only (owner of the GpuDevice immediate context). No per-frame heap allocation: shaders,
// samplers, constant buffers, query sets, counters and staging buffers are created once in Create(); the
// intermediate textures are recreated only when the frame size changes. All resources are released by Reset/Destroy or
// when the engine drops the pass, so an off stage costs nothing.
#include "aa/aa_pass.h"

#include "core/log.h"

#include "g_cs_aa_stats.h"
#include "g_ps_aa_edge.h"
#include "g_ps_aa_temporal.h"
#include "g_ps_aa_temporal_mrt.h"
#include "g_ps_aa_weights.h"
#include "g_ps_aa_weights_directional.h"
#include "g_vs_aa_temporal.h"
#include "g_vs_fullscreen.h"

#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <utility>

namespace moonsr {
namespace {

using Microsoft::WRL::ComPtr;

constexpr uint32_t kQuerySets = 6;
constexpr uint32_t kSamples = 8;
constexpr uint32_t kReadbackSlots = 4;
constexpr uint32_t kStatsInterval = 4; // refresh status periodically, outside the critical path of most frames
constexpr uint32_t kStatsGrid = 128; // samples per axis (16x16 groups of 8x8 threads)

// Mirrors AaConstants in shaders/aa/aa_common.hlsli. Keep in sync.
struct AaConstants {
    float texSize[2];
    float texelSize[2];
    float contentOrigin[2];
    float contentSize[2];
    float strength;
    float edgeThreshold;
    float edgeThresholdMin;
    float outputScale;
    uint32_t quality;
    uint32_t protectText;
    uint32_t debug;
    uint32_t protectHud;
    // Temporal tier. The spatial passes ignore these fields.
    float motionCells[2];
    float motionScale;
    float historyWeight;
    uint32_t sceneCutIndex;
    uint32_t useHudMask;
    float motionCellsPerContent[2];
};
static_assert(sizeof(AaConstants) == 96, "AaConstants must match the HLSL constant buffer");

// Mirrors AaStatsConstants in shaders/aa/aa_stats_cs.hlsl.
struct AaStatsConstants {
    float texSize[2];
    float texelSize[2];
    float contentOrigin[2];
    float contentSize[2];
    float edgeThreshold;
    float edgeThresholdMin;
    uint32_t grid[2];
};
static_assert(sizeof(AaStatsConstants) == 48, "AaStatsConstants must match the HLSL constant buffer");

float ClampFinite(float v, float lo, float hi, float fallback) {
    return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
}

AaSettings Sanitize(const AaSettings& in) {
    const AaSettings def;
    AaSettings s = in;
    if (static_cast<uint32_t>(s.mode) > static_cast<uint32_t>(AaMode::Temporal)) s.mode = AaMode::Off;
    if (static_cast<uint32_t>(s.quality) > static_cast<uint32_t>(AaQuality::Quality)) s.quality = def.quality;
    if (static_cast<uint32_t>(s.debugView) > static_cast<uint32_t>(AaDebugView::TemporalRefine)) s.debugView = AaDebugView::None;
    s.strength = ClampFinite(s.strength, 0.0f, 1.0f, def.strength);
    s.edgeThreshold = ClampFinite(s.edgeThreshold, 0.02f, 0.5f, def.edgeThreshold);
    s.edgeThresholdMin = ClampFinite(s.edgeThresholdMin, 0.0f, 0.2f, def.edgeThresholdMin);
    return s;
}

struct QuerySet {
    ComPtr<ID3D11Query> disjoint, begin, end;
    bool pending = false;
};

struct QueryRing {
    QuerySet sets[kQuerySets];
    double samples[kSamples]{};
    uint32_t sampleNext = 0, sampleCount = 0;
    uint32_t next = 0;
};

double Median(const QueryRing& ring) {
    if (ring.sampleCount == 0) return 0.0;
    std::array<double, kSamples> v{};
    for (uint32_t i = 0; i < ring.sampleCount; ++i) v[i] = ring.samples[i];
    std::sort(v.begin(), v.begin() + ring.sampleCount);
    return v[ring.sampleCount / 2];
}

// The edge mask is recreated only when the frame size changes.
struct Targets {
    Size size;
    ComPtr<ID3D11Texture2D> edge;
    ComPtr<ID3D11RenderTargetView> edgeRtv;
    ComPtr<ID3D11ShaderResourceView> edgeSrv;

    void Reset() {
        edgeSrv.Reset();
        edgeRtv.Reset();
        edge.Reset();
        size = {};
    }
};

struct HistorySurface {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> srv;
};

// The two resolved surfaces swap when we write display and history in the same draw.
struct HistoryTargets {
    Size size;
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    HistorySurface spatial, previous, next;
    bool spatialTried = false, nextTried = false;

    void Reset() {
        *this = {};
    }
};

class AaPassImpl final : public AaPass {
public:
    static std::unique_ptr<AaPass> Create(GpuDevice& device, std::wstring& error, bool measureGpuTime);

    void SetSettings(const AaSettings& settings) override {
        const AaSettings clean = Sanitize(settings);
        if (!(clean == settings_)) {
            settings_ = clean;
            InvalidateHistory();
        }
    }

    bool Apply(ID3D11ShaderResourceView* src, Size srcSize, ID3D11RenderTargetView* dst, Size dstSize,
               const RectI& contentInDst, float outputPixelScale, const AaMotionInput* motion) override;

    void Reset() override {
        // Drop the measurement window so the next reading describes the new scene, and restart temporal history.
        // Pending timestamp queries are left alone: the GPU may still own them, and Apply only starts a new set when
        // that set is free.
        timing_.sampleCount = timing_.sampleNext = 0;
        coverageEma_ = -1.0f;
        appliedFrames_ = 0;
        InvalidateHistory();
    }

    AaStats Stats() const override;

private:
    explicit AaPassImpl(GpuDevice& device) : device_(device) {}

    bool Init(std::wstring& error, bool measureGpuTime);
    bool EnsureTargets(Size size);
    bool EnsureHistory(Size size, DXGI_FORMAT format);
    bool EnsureSpatialHistoryTarget();
    bool EnsureNextHistoryTarget();
    HRESULT CreateHistorySurface(HistorySurface& surface, bool createRtv);
    void InvalidateHistory();
    void CollectTimings();
    void CollectStats();
    void SetDrawState();

    GpuDevice& device_;
    AaSettings settings_;
    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11VertexShader> vsTemporal_;
    ComPtr<ID3D11PixelShader> psEdge_, psWeights_, psWeightsDirectional_, psTemporal_, psTemporalMrt_;
    ComPtr<ID3D11ComputeShader> csStats_;
    ComPtr<ID3D11Buffer> cbDraw_, cbStats_;
    ComPtr<ID3D11SamplerState> sampler_, pointSampler_;
    ComPtr<ID3D11Buffer> counter_, counterStaging_[kReadbackSlots];
    ComPtr<ID3D11UnorderedAccessView> counterUav_;
    bool readbackPending_[kReadbackSlots]{};
    uint32_t readbackNext_ = 0;

    Targets targets_;
    HistoryTargets history_;
    RectI historyContent_{};
    bool historyValid_ = false;
    uint32_t historyFrames_ = 0;
    bool temporalUsedLast_ = false;
    std::wstring temporalFallback_;
    QueryRing timing_;
    bool timingAvailable_ = false;
    uint64_t appliedFrames_ = 0;
    float coverageEma_ = -1.0f; // < 0: no reading yet
    bool logOnce_ = false;
};

bool AaPassImpl::Init(std::wstring& error, bool measureGpuTime) {
    ID3D11Device1* d = device_.Device();
    HRESULT hr = d->CreateVertexShader(g_vs_fullscreen, sizeof(g_vs_fullscreen), nullptr, &vs_);
    if (SUCCEEDED(hr)) hr = d->CreateVertexShader(g_vs_aa_temporal, sizeof(g_vs_aa_temporal), nullptr, &vsTemporal_);
    if (SUCCEEDED(hr)) hr = d->CreatePixelShader(g_ps_aa_edge, sizeof(g_ps_aa_edge), nullptr, &psEdge_);
    if (SUCCEEDED(hr)) hr = d->CreatePixelShader(g_ps_aa_weights, sizeof(g_ps_aa_weights), nullptr, &psWeights_);
    if (SUCCEEDED(hr))
        hr = d->CreatePixelShader(g_ps_aa_weights_directional, sizeof(g_ps_aa_weights_directional), nullptr,
                                 &psWeightsDirectional_);
    if (SUCCEEDED(hr)) hr = d->CreatePixelShader(g_ps_aa_temporal, sizeof(g_ps_aa_temporal), nullptr, &psTemporal_);
    if (SUCCEEDED(hr)) hr = d->CreateComputeShader(g_cs_aa_stats, sizeof(g_cs_aa_stats), nullptr, &csStats_);
    if (FAILED(hr)) {
        error = L"Anti-aliasing shaders could not be created: " + HrToString(hr);
        return false;
    }
    d->CreatePixelShader(g_ps_aa_temporal_mrt, sizeof(g_ps_aa_temporal_mrt), nullptr, &psTemporalMrt_);

    D3D11_BUFFER_DESC cb{};
    cb.Usage = D3D11_USAGE_DYNAMIC;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    cb.ByteWidth = sizeof(AaConstants);
    hr = d->CreateBuffer(&cb, nullptr, &cbDraw_);
    cb.ByteWidth = sizeof(AaStatsConstants);
    if (SUCCEEDED(hr)) hr = d->CreateBuffer(&cb, nullptr, &cbStats_);

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    if (SUCCEEDED(hr)) hr = d->CreateSamplerState(&sd, &sampler_);
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    if (SUCCEEDED(hr)) hr = d->CreateSamplerState(&sd, &pointSampler_);

    // Two counters (aliased-edge samples, samples taken), copied to a small staging ring a few frames later.
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = 2 * sizeof(uint32_t);
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    bd.StructureByteStride = sizeof(uint32_t);
    if (SUCCEEDED(hr)) hr = d->CreateBuffer(&bd, nullptr, &counter_);
    if (SUCCEEDED(hr)) hr = d->CreateUnorderedAccessView(counter_.Get(), nullptr, &counterUav_);
    D3D11_BUFFER_DESC st{};
    st.ByteWidth = 2 * sizeof(uint32_t);
    st.Usage = D3D11_USAGE_STAGING;
    st.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    for (ComPtr<ID3D11Buffer>& b : counterStaging_)
        if (SUCCEEDED(hr)) hr = d->CreateBuffer(&st, nullptr, &b);

    if (FAILED(hr)) {
        error = L"Anti-aliasing resources could not be created: " + HrToString(hr);
        return false;
    }

    if (!measureGpuTime) return true;
    timingAvailable_ = true;
    for (QuerySet& q : timing_.sets) {
        D3D11_QUERY_DESC qd{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
        hr = d->CreateQuery(&qd, &q.disjoint);
        qd.Query = D3D11_QUERY_TIMESTAMP;
        if (SUCCEEDED(hr)) hr = d->CreateQuery(&qd, &q.begin);
        if (SUCCEEDED(hr)) hr = d->CreateQuery(&qd, &q.end);
        if (FAILED(hr)) {
            timingAvailable_ = false;
            break;
        }
    }
    if (!timingAvailable_)
        MSR_LOG_WARN(L"Anti-aliasing: GPU timing queries unavailable; the cost will read 0 ms");
    return true;
}

bool AaPassImpl::EnsureTargets(Size size) {
    if (targets_.size == size && targets_.edgeSrv) return true;
    targets_.Reset();
    InvalidateHistory();

    D3D11_TEXTURE2D_DESC td{};
    td.Width = size.width;
    td.Height = size.height;
    td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    ID3D11Device1* d = device_.Device();
    td.Format = DXGI_FORMAT_R8_UINT;
    HRESULT hr = d->CreateTexture2D(&td, nullptr, &targets_.edge);
    if (SUCCEEDED(hr)) hr = d->CreateRenderTargetView(targets_.edge.Get(), nullptr, &targets_.edgeRtv);
    if (SUCCEEDED(hr)) hr = d->CreateShaderResourceView(targets_.edge.Get(), nullptr, &targets_.edgeSrv);
    if (FAILED(hr)) {
        if (!logOnce_) {
            logOnce_ = true;
            MSR_LOG_ERROR(L"Anti-aliasing intermediates could not be created ({}x{}): {}", size.width, size.height,
                          HrToString(hr));
        }
        targets_.Reset();
        return false;
    }
    targets_.size = size;
    return true;
}

HRESULT AaPassImpl::CreateHistorySurface(HistorySurface& surface, bool createRtv) {
    D3D11_TEXTURE2D_DESC td{};
    td.Width = history_.size.width;
    td.Height = history_.size.height;
    td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
    td.Format = history_.format;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

    ID3D11Device1* d = device_.Device();
    HistorySurface created;
    HRESULT hr = d->CreateTexture2D(&td, nullptr, &created.texture);
    if (SUCCEEDED(hr) && createRtv) hr = d->CreateRenderTargetView(created.texture.Get(), nullptr, &created.rtv);
    if (SUCCEEDED(hr)) hr = d->CreateShaderResourceView(created.texture.Get(), nullptr, &created.srv);
    if (SUCCEEDED(hr)) surface = std::move(created);
    return hr;
}

bool AaPassImpl::EnsureHistory(Size size, DXGI_FORMAT format) {
    if (history_.size == size && history_.format == format && history_.previous.srv) return true;
    history_.Reset();
    InvalidateHistory();
    if (size.Empty() || format == DXGI_FORMAT_UNKNOWN) return false;
    history_.size = size;
    history_.format = format;

    const HRESULT hr = CreateHistorySurface(history_.previous, false);
    if (FAILED(hr)) {
        if (!logOnce_) {
            logOnce_ = true;
            MSR_LOG_ERROR(L"Anti-aliasing temporal history could not be created ({}x{}, format {}): {}",
                          size.width, size.height, static_cast<uint32_t>(format), HrToString(hr));
        }
        history_.Reset();
        return false;
    }
    return true;
}

bool AaPassImpl::EnsureSpatialHistoryTarget() {
    if (!history_.spatialTried) {
        history_.spatialTried = true;
        CreateHistorySurface(history_.spatial, true);
    }
    return history_.spatial.rtv != nullptr;
}

bool AaPassImpl::EnsureNextHistoryTarget() {
    if (psTemporalMrt_ && !history_.nextTried) {
        history_.nextTried = true;
        // If the second target cannot be created, keep resolving with a history copy.
        const HRESULT hr = device_.Device()->CreateRenderTargetView(history_.previous.texture.Get(), nullptr,
                                                                      &history_.previous.rtv);
        if (SUCCEEDED(hr) && FAILED(CreateHistorySurface(history_.next, true))) history_.previous.rtv.Reset();
    }
    return history_.next.rtv != nullptr;
}

void AaPassImpl::InvalidateHistory() {
    // A reset can retry an earlier allocation failure without dropping usable textures.
    if (!history_.spatial.rtv) history_.spatialTried = false;
    if (!history_.next.rtv) history_.nextTried = false;
    historyValid_ = false;
    historyFrames_ = 0;
    temporalUsedLast_ = false;
    temporalFallback_.clear();
}

void AaPassImpl::SetDrawState() {
    ID3D11DeviceContext1* ctx = device_.Context();
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs_.Get(), nullptr, 0);
    ctx->RSSetState(nullptr);
    ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFFu);
    ctx->OMSetDepthStencilState(nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, cbDraw_.GetAddressOf());
    ID3D11SamplerState* samplers[2] = {sampler_.Get(), pointSampler_.Get()};
    ctx->PSSetSamplers(0, 2, samplers);
}

bool AaPassImpl::Apply(ID3D11ShaderResourceView* src, Size srcSize, ID3D11RenderTargetView* dst, Size dstSize,
                       const RectI& contentInDst, float outputPixelScale, const AaMotionInput* motion) {
    if (!src || !dst || srcSize.Empty() || dstSize.Empty()) return false;
    if (srcSize.width != dstSize.width || srcSize.height != dstSize.height) {
        if (!logOnce_) {
            logOnce_ = true;
            MSR_LOG_ERROR(L"Anti-aliasing needs matching source and destination sizes ({}x{} vs {}x{}); skipped",
                          srcSize.width, srcSize.height, dstSize.width, dstSize.height);
        }
        return false;
    }
    if (!EnsureTargets(srcSize)) return false;

    RectI content = contentInDst;
    if (content.Empty()) content = {0, 0, static_cast<int32_t>(srcSize.width), static_cast<int32_t>(srcSize.height)};
    content.left = std::clamp(content.left, 0, static_cast<int32_t>(srcSize.width) - 1);
    content.top = std::clamp(content.top, 0, static_cast<int32_t>(srcSize.height) - 1);
    content.right = std::clamp(content.right, content.left + 1, static_cast<int32_t>(srcSize.width));
    content.bottom = std::clamp(content.bottom, content.top + 1, static_cast<int32_t>(srcSize.height));

    // Store history only for real frames. For a seed or a missing field the spatial blend can write straight to dst.
    const bool temporal = settings_.mode == AaMode::Temporal && settings_.strength > 0.0f &&
                          settings_.debugView != AaDebugView::EdgeMask && settings_.debugView != AaDebugView::BlendWeight;
    const bool real = !motion || motion->realFrame;
    ComPtr<ID3D11Texture2D> dstTexture;
    UINT historySource = 0;
    bool copyWholeFrame = false;
    bool useHistory = false, updateHistory = false, writeHistoryWithResolve = false;
    if (temporal && real) {
        const bool field = motion && motion->flow && !motion->cells.Empty();
        const bool seed = motion && motion->seedHistory;
        if (content != historyContent_) InvalidateHistory();
        if (field || seed) {
            ComPtr<ID3D11Resource> dstResource;
            dst->GetResource(&dstResource);
            D3D11_TEXTURE2D_DESC desc{};
            if (SUCCEEDED(dstResource.As(&dstTexture))) dstTexture->GetDesc(&desc);
            D3D11_RENDER_TARGET_VIEW_DESC view{};
            dst->GetDesc(&view);
            const bool singleView = view.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D;
            const bool arrayView = view.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2DARRAY &&
                                   view.Texture2DArray.ArraySize == 1;
            const UINT mip = singleView ? view.Texture2D.MipSlice : arrayView ? view.Texture2DArray.MipSlice : 0;
            const bool canStoreHistory = (singleView || arrayView) && desc.SampleDesc.Count == 1 &&
                                         desc.SampleDesc.Quality == 0 && mip < desc.MipLevels &&
                                         std::max(1u, desc.Width >> mip) == dstSize.width &&
                                         std::max(1u, desc.Height >> mip) == dstSize.height;
            if (canStoreHistory && EnsureHistory(srcSize, view.Format)) {
                const bool historyReady = field && !motion->sceneCut && historyValid_;
                useHistory = historyReady && EnsureSpatialHistoryTarget();
                updateHistory = true;
                const bool singleSurface = singleView && desc.MipLevels == 1 && desc.ArraySize == 1 &&
                                           view.Format == desc.Format;
                writeHistoryWithResolve = useHistory && singleSurface &&
                                          settings_.debugView != AaDebugView::TemporalRefine && EnsureNextHistoryTarget();
                historySource = D3D11CalcSubresource(mip, arrayView ? view.Texture2DArray.FirstArraySlice : 0,
                                                     desc.MipLevels);
                copyWholeFrame = singleSurface && content.left == 0 && content.top == 0 &&
                                 content.Width() == static_cast<int32_t>(dstSize.width) &&
                                 content.Height() == static_cast<int32_t>(dstSize.height);
                if (useHistory) temporalFallback_.clear();
                else if (historyReady) temporalFallback_ = L"Temporal resolve target is unavailable. Showing Spatial.";
                else if (motion->sceneCut) temporalFallback_ = L"Temporal reset after a scene cut.";
                else temporalFallback_ = L"Temporal is building history.";
            } else {
                InvalidateHistory();
                temporalFallback_ = L"Temporal history is unavailable. Showing Spatial.";
            }
        } else {
            InvalidateHistory();
            temporalFallback_ = L"Temporal is waiting for motion estimation. Showing Spatial.";
        }
        temporalUsedLast_ = useHistory;
    } else if (!temporal) {
        temporalUsedLast_ = false;
        temporalFallback_.clear();
    }

    AaConstants c{};
    c.texSize[0] = static_cast<float>(srcSize.width);
    c.texSize[1] = static_cast<float>(srcSize.height);
    c.texelSize[0] = 1.0f / static_cast<float>(srcSize.width);
    c.texelSize[1] = 1.0f / static_cast<float>(srcSize.height);
    c.contentOrigin[0] = static_cast<float>(content.left);
    c.contentOrigin[1] = static_cast<float>(content.top);
    c.contentSize[0] = static_cast<float>(content.Width());
    c.contentSize[1] = static_cast<float>(content.Height());
    c.strength = settings_.strength;
    c.edgeThreshold = settings_.edgeThreshold;
    c.edgeThresholdMin = settings_.edgeThresholdMin;
    c.outputScale = ClampFinite(outputPixelScale, 0.25f, 16.0f, 1.0f);
    c.quality = static_cast<uint32_t>(settings_.quality);
    c.protectText = settings_.protectText ? 1u : 0u;
    c.protectHud = settings_.protectHud ? 1u : 0u;
    c.debug = static_cast<uint32_t>(settings_.debugView);
    if (useHistory) {
        c.motionCells[0] = static_cast<float>(motion->cells.width);
        c.motionCells[1] = static_cast<float>(motion->cells.height);
        c.motionScale = ClampFinite(motion->stageScale, 0.05f, 16.0f, 1.0f);
        c.sceneCutIndex = motion->stats ? motion->sceneCutIndex : ~0u;
        c.useHudMask = settings_.protectHud && motion->staticMask ? 1u : 0u;
        c.motionCellsPerContent[0] = c.motionCells[0];
        c.motionCellsPerContent[1] = c.motionCells[1];
        if (std::isfinite(motion->cellSizePx) && motion->cellSizePx > 0.0f && !motion->frameSize.Empty()) {
            c.motionCellsPerContent[0] = static_cast<float>(motion->frameSize.width) / motion->cellSizePx;
            c.motionCellsPerContent[1] = static_cast<float>(motion->frameSize.height) / motion->cellSizePx;
        }
    }
    c.historyWeight = 0.85f * settings_.strength;

    ID3D11DeviceContext1* ctx = device_.Context();
    D3D11_MAPPED_SUBRESOURCE m{};
    HRESULT hr = ctx->Map(cbDraw_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
    if (FAILED(hr)) {
        if (!logOnce_) {
            logOnce_ = true;
            MSR_LOG_ERROR(L"Anti-aliasing constant buffer map failed: {}", HrToString(hr));
        }
        return false;
    }
    std::memcpy(m.pData, &c, sizeof(c));
    ctx->Unmap(cbDraw_.Get(), 0);

    QuerySet* q = nullptr;
    if (timingAvailable_ && !timing_.sets[timing_.next].pending) {
        q = &timing_.sets[timing_.next];
        ctx->Begin(q->disjoint.Get());
        ctx->End(q->begin.Get());
    }

    const D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(dstSize.width), static_cast<float>(dstSize.height),
                            0.0f, 1.0f};
    SetDrawState();
    ctx->RSSetViewports(1, &vp);
    ID3D11RenderTargetView* nullRtv = nullptr;

    if (settings_.debugView == AaDebugView::EdgeMask || settings_.strength > 0.0f) {
        ctx->OMSetRenderTargets(1, targets_.edgeRtv.GetAddressOf(), nullptr);
        ctx->PSSetShader(psEdge_.Get(), nullptr, 0);
        ctx->PSSetShaderResources(0, 1, &src);
        ctx->Draw(3, 0);
    }

    // Compute the weights and resolve the spatial image in one draw.
    ID3D11RenderTargetView* blendTarget = useHistory ? history_.spatial.rtv.Get() : dst;
    ctx->OMSetRenderTargets(1, &blendTarget, nullptr);
    ctx->PSSetShader(settings_.mode == AaMode::Directional ? psWeightsDirectional_.Get() : psWeights_.Get(), nullptr, 0);
    ID3D11ShaderResourceView* spatialInputs[] = {src, targets_.edgeSrv.Get()};
    ctx->PSSetShaderResources(0, 2, spatialInputs);
    ctx->Draw(3, 0);
    ctx->OMSetRenderTargets(1, &nullRtv, nullptr);
    ID3D11ShaderResourceView* nullSpatialInputs[2]{};
    ctx->PSSetShaderResources(0, 2, nullSpatialInputs);

    // The fullscreen vertices read the same-pair cut flag. The pixels read Spatial, edges, history, flow and HUD.
    if (useHistory) {
        ID3D11ShaderResourceView* temporalInputs[] = {
            history_.spatial.srv.Get(), targets_.edgeSrv.Get(), nullptr, history_.previous.srv.Get(), motion->flow,
            nullptr,
            c.useHudMask ? motion->staticMask : nullptr,
        };
        ID3D11RenderTargetView* resolveTargets[] = {dst, history_.next.rtv.Get()};
        ctx->OMSetRenderTargets(writeHistoryWithResolve ? 2 : 1, resolveTargets, nullptr);
        ctx->VSSetShader(vsTemporal_.Get(), nullptr, 0);
        ctx->VSSetConstantBuffers(0, 1, cbDraw_.GetAddressOf());
        ctx->VSSetShaderResources(5, 1, &motion->stats);
        ctx->PSSetShader(writeHistoryWithResolve ? psTemporalMrt_.Get() : psTemporal_.Get(), nullptr, 0);
        ctx->PSSetShaderResources(0, ARRAYSIZE(temporalInputs), temporalInputs);
        ctx->Draw(3, 0);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        ID3D11ShaderResourceView* nullTemporalInputs[ARRAYSIZE(temporalInputs)]{};
        ctx->PSSetShaderResources(0, ARRAYSIZE(nullTemporalInputs), nullTemporalInputs);
        ctx->VSSetShaderResources(5, 1, nullTemporalInputs);
        ID3D11Buffer* nullVertexConstants = nullptr;
        ctx->VSSetConstantBuffers(0, 1, &nullVertexConstants);
    }
    if (updateHistory) {
        if (writeHistoryWithResolve) std::swap(history_.previous, history_.next);
        else if (copyWholeFrame) ctx->CopyResource(history_.previous.texture.Get(), dstTexture.Get());
        else {
            // Every history sample stays inside the current content. A change to it reseeds history.
            const UINT left = static_cast<UINT>(content.left), top = static_cast<UINT>(content.top);
            const D3D11_BOX box{left, top, 0, static_cast<UINT>(content.right), static_cast<UINT>(content.bottom), 1};
            ctx->CopySubresourceRegion(history_.previous.texture.Get(), 0, left, top, 0,
                                       dstTexture.Get(), historySource, &box);
        }
        historyContent_ = content;
        historyValid_ = true;
        historyFrames_ = useHistory ? historyFrames_ + 1 : 1;
    }
    ctx->PSSetShader(nullptr, nullptr, 0);

    if (q) {
        ctx->End(q->end.Get());
        ctx->End(q->disjoint.Get());
        q->pending = true;
        timing_.next = (timing_.next + 1) % kQuerySets;
    }

    // Periodic status sampling. Skip the dispatch if its staging slot is still busy.
    if ((appliedFrames_ % kStatsInterval) == 0 && !readbackPending_[readbackNext_]) {
        AaStatsConstants sc{};
        sc.texSize[0] = c.texSize[0];
        sc.texSize[1] = c.texSize[1];
        sc.texelSize[0] = c.texelSize[0];
        sc.texelSize[1] = c.texelSize[1];
        sc.contentOrigin[0] = c.contentOrigin[0];
        sc.contentOrigin[1] = c.contentOrigin[1];
        sc.contentSize[0] = c.contentSize[0];
        sc.contentSize[1] = c.contentSize[1];
        sc.edgeThreshold = settings_.edgeThreshold;
        sc.edgeThresholdMin = settings_.edgeThresholdMin;
        sc.grid[0] = sc.grid[1] = kStatsGrid;
        hr = ctx->Map(cbStats_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
        if (SUCCEEDED(hr)) {
            std::memcpy(m.pData, &sc, sizeof(sc));
            ctx->Unmap(cbStats_.Get(), 0);
            const UINT zeros[4] = {0, 0, 0, 0};
            ctx->ClearUnorderedAccessViewUint(counterUav_.Get(), zeros);
            ctx->CSSetShader(csStats_.Get(), nullptr, 0);
            ctx->CSSetShaderResources(0, 1, &src);
            ctx->CSSetUnorderedAccessViews(0, 1, counterUav_.GetAddressOf(), nullptr);
            ctx->CSSetConstantBuffers(0, 1, cbStats_.GetAddressOf());
            ctx->CSSetSamplers(0, 1, sampler_.GetAddressOf());
            ctx->Dispatch(kStatsGrid / 8, kStatsGrid / 8, 1);
            ID3D11ShaderResourceView* nullCsSrv = nullptr;
            ctx->CSSetShaderResources(0, 1, &nullCsSrv);
            ID3D11UnorderedAccessView* nullUav = nullptr;
            ctx->CSSetUnorderedAccessViews(0, 1, &nullUav, nullptr);
            ctx->CSSetShader(nullptr, nullptr, 0);
            ctx->CopyResource(counterStaging_[readbackNext_].Get(), counter_.Get());
            readbackPending_[readbackNext_] = true;
            readbackNext_ = (readbackNext_ + 1) % kReadbackSlots;
        }
    }
    CollectTimings();
    CollectStats();
    ++appliedFrames_;
    return true;
}

void AaPassImpl::CollectTimings() {
    if (!timingAvailable_) return;
    ID3D11DeviceContext1* ctx = device_.Context();
    for (QuerySet& q : timing_.sets) {
        if (!q.pending) continue;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
        if (ctx->GetData(q.disjoint.Get(), &dj, sizeof(dj), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
        UINT64 t0 = 0, t1 = 0;
        if (ctx->GetData(q.begin.Get(), &t0, sizeof(t0), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
            ctx->GetData(q.end.Get(), &t1, sizeof(t1), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
            continue;
        q.pending = false;
        if (dj.Disjoint || dj.Frequency == 0 || t1 < t0) continue;
        timing_.samples[timing_.sampleNext] =
            static_cast<double>(t1 - t0) * 1000.0 / static_cast<double>(dj.Frequency);
        timing_.sampleNext = (timing_.sampleNext + 1) % kSamples;
        timing_.sampleCount = std::min(timing_.sampleCount + 1, kSamples);
    }
}

void AaPassImpl::CollectStats() {
    ID3D11DeviceContext1* ctx = device_.Context();
    for (uint32_t i = 0; i < kReadbackSlots; ++i) {
        if (!readbackPending_[i]) continue;
        D3D11_MAPPED_SUBRESOURCE m{};
        const HRESULT hr = ctx->Map(counterStaging_[i].Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) continue;
        if (FAILED(hr)) {
            readbackPending_[i] = false;
            continue;
        }
        const auto* counts = static_cast<const uint32_t*>(m.pData);
        const uint32_t edges = counts[0], total = counts[1];
        ctx->Unmap(counterStaging_[i].Get(), 0);
        readbackPending_[i] = false;
        if (total == 0) continue;
        const float coverage = static_cast<float>(edges) / static_cast<float>(total);
        coverageEma_ = coverageEma_ < 0.0f ? coverage : coverageEma_ + (coverage - coverageEma_) * 0.15f;
    }
}

AaStats AaPassImpl::Stats() const {
    AaStats st;
    st.active = settings_.mode != AaMode::Off && appliedFrames_ > 0;
    st.modeInEffect = settings_.mode == AaMode::Off ? AaMode::Off
                    : settings_.mode == AaMode::Directional ? AaMode::Directional
                    : settings_.mode == AaMode::Temporal && temporalUsedLast_ ? AaMode::Temporal
                                                             : AaMode::Spatial;
    st.edgeCoverage = coverageEma_ < 0.0f ? 0.0f : coverageEma_;
    st.strengthInEffect = settings_.strength;
    st.gpuMs = Median(timing_);
    st.historyFrames = settings_.mode == AaMode::Temporal ? historyFrames_ : 0;
    if (settings_.mode == AaMode::Temporal) st.reason = temporalFallback_;
    return st;
}

std::unique_ptr<AaPass> AaPassImpl::Create(GpuDevice& device, std::wstring& error, bool measureGpuTime) {
    auto pass = std::unique_ptr<AaPassImpl>(new AaPassImpl(device));
    if (!pass->Init(error, measureGpuTime)) return nullptr;
    MSR_LOG_INFO(L"Anti-aliasing (spatial, pattern-based) ready on '{}'", device.Info().name);
    return pass;
}

} // namespace

std::unique_ptr<AaPass> AaPass::Create(GpuDevice& device, std::wstring& error, bool measureGpuTime) {
    return AaPassImpl::Create(device, error, measureGpuTime);
}

} // namespace moonsr
