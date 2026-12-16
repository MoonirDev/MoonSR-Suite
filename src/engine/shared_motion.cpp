#include "engine/shared_motion.h"

#include "capture/capture_source.h"
#include "core/log.h"
#include "gpu/cross_adapter.h"
#include "neural/neural_bridge.h"
#include "g_cs_motion_adapt.h"
#include "g_cs_motion_adapt_local.h"
#include "g_cs_motion_pack.h"
#include "g_cs_shared_depth.h"
#include "g_cs_shared_depth_fit.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <list>
#include <wrl/client.h>

namespace moonsr {
namespace {
using Microsoft::WRL::ComPtr;

Size RectSize(const RectI& rect) {
    return rect.Empty() ? Size{} : Size{static_cast<uint32_t>(rect.Width()), static_cast<uint32_t>(rect.Height())};
}

void SetCellUvScale(Size frame, const MotionFieldView& field, float (&uvScale)[2]) {
    uvScale[0] = frame.width / (field.cellSizePx * field.cells.width);
    uvScale[1] = frame.height / (field.cellSizePx * field.cells.height);
}

struct Texture {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> srv;
    ComPtr<ID3D11UnorderedAccessView> uav;

    bool Ensure(GpuDevice& gpu, Size wanted, uint32_t slices, DXGI_FORMAT format = DXGI_FORMAT_R32G32B32A32_FLOAT) {
        if (size == wanted && uav) return true;
        *this = {};
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = wanted.width;
        desc.Height = wanted.height;
        desc.ArraySize = slices;
        desc.MipLevels = desc.SampleDesc.Count = 1;
        desc.Format = format;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        auto* device = gpu.Device();
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &texture)) ||
            FAILED(device->CreateShaderResourceView(texture.Get(), nullptr, &srv)) ||
            FAILED(device->CreateUnorderedAccessView(texture.Get(), nullptr, &uav))) return false;
        size = wanted;
        return true;
    }

    Size size;
};

class MotionDispatch {
public:
    bool Run(GpuDevice& gpu, const BYTE* code, size_t codeSize, const void* constants,
             const std::array<ID3D11ShaderResourceView*, 4>& source,
             const std::array<ID3D11UnorderedAccessView*, 2>& target, Size extent, uint32_t slices,
             ID3D11SamplerState* sampler = nullptr) {
        auto* device = gpu.Device();
        if (!shader_ && FAILED(device->CreateComputeShader(code, codeSize, nullptr, &shader_))) return false;
        if (!cb_) {
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = 32;
            desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            if (FAILED(device->CreateBuffer(&desc, nullptr, &cb_))) return false;
        }
        auto* context = gpu.Context();
        context->UpdateSubresource(cb_.Get(), 0, nullptr, constants, 0, 0);
        context->CSSetShader(shader_.Get(), nullptr, 0);
        context->CSSetConstantBuffers(0, 1, cb_.GetAddressOf());
        context->CSSetShaderResources(0, 4, source.data());
        if (sampler) context->CSSetSamplers(0, 1, &sampler);
        context->CSSetUnorderedAccessViews(0, 2, target.data(), nullptr);
        context->Dispatch((extent.width + 7) / 8, (extent.height + 7) / 8, slices);
        ID3D11ShaderResourceView* emptySrv[4]{};
        ID3D11UnorderedAccessView* emptyUav[2]{};
        context->CSSetShaderResources(0, 4, emptySrv);
        context->CSSetUnorderedAccessViews(0, 2, emptyUav, nullptr);
        return true;
    }

private:
    ComPtr<ID3D11ComputeShader> shader_;
    ComPtr<ID3D11Buffer> cb_;
};

struct AdaptedField {
    uint64_t epoch = 0;
    Size content;
    Texture flow;
    ComPtr<ID3D11Buffer> stats;
    ComPtr<ID3D11ShaderResourceView> statsSrv;
    ComPtr<ID3D11UnorderedAccessView> statsUav;

    bool EnsureStats(ID3D11Device* device) {
        if (statsUav) return true;
        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = sizeof(uint32_t);
        bd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        sd.Format = DXGI_FORMAT_R32_UINT;
        sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        sd.Buffer.NumElements = 1;
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.Format = sd.Format;
        ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        ud.Buffer.NumElements = 1;
        return SUCCEEDED(device->CreateBuffer(&bd, nullptr, stats.ReleaseAndGetAddressOf())) &&
               SUCCEEDED(device->CreateShaderResourceView(stats.Get(), &sd, statsSrv.ReleaseAndGetAddressOf())) &&
               SUCCEEDED(device->CreateUnorderedAccessView(stats.Get(), &ud, statsUav.ReleaseAndGetAddressOf()));
    }
};

struct AdapterViews {
    enum Slot { Flow, Mask, Depth0, Depth1, Count };
    explicit AdapterViews(GpuDevice& device) : gpu(&device) {}
    GpuDevice* gpu;
    struct UploadSlot {
        std::unique_ptr<CrossAdapterLink> link;
        ComPtr<ID3D11ShaderResourceView> view;
        uint64_t epoch = 0;
    };
    std::array<UploadSlot, Count> uploads;
    MotionDispatch adapt;
    std::list<AdaptedField> fields;
    bool warned = false;

    ID3D11ShaderResourceView* Upload(GpuDevice& source, ID3D11Texture2D* texture, uint64_t epoch, Slot slot) {
        auto& [link, view, uploaded] = uploads[slot];
        if (uploaded == epoch) return view.Get();
        uploaded = epoch;
        std::wstring error;
        if (!link) link = CrossAdapterLink::Create(source, *gpu, error);
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        const RectI rect{0, 0, static_cast<int32_t>(desc.Width), static_cast<int32_t>(desc.Height)};
        auto* copy = link ? link->Transfer(texture, rect, error) : nullptr;
        ComPtr<ID3D11Resource> current;
        if (view) view->GetResource(&current);
        if (copy && current.Get() == copy) return view.Get();
        view.Reset();
        if (copy) gpu->Device()->CreateShaderResourceView(copy, nullptr, &view);
        if (!view && !warned) {
            MSR_LOG_WARN(L"Shared motion transfer to '{}' failed: {}", gpu->Info().name, error);
            warned = true;
        }
        return view.Get();
    }
};
} // namespace

struct SharedMotion::Impl {
    explicit Impl(GpuDevice& device) : gpu(device) {}

    GpuDevice& gpu;
    std::unique_ptr<MotionEstimator> estimator;
    MotionSample sample;
    RectI lastRect;
    Size lastTexture;
    int64_t lastQpc = 0;
    uint64_t lastSequence = 0, epoch = 0, packedEpoch = 0;
    MotionDispatch pack;
    Texture packed;
    Texture neuralGuide;
    uint64_t neuralEpoch = 0;
    std::list<AdapterViews> adapters;
    bool creationFailed = false;
    MotionDispatch depthFit, depthFuse;
    ComPtr<ID3D11Buffer> fitData;
    ComPtr<ID3D11ShaderResourceView> fitSrv;
    ComPtr<ID3D11UnorderedAccessView> fitUav;
    ComPtr<ID3D11SamplerState> depthSampler;
    std::array<Texture, 2> depth;
    std::array<uint64_t, 2> depthEpoch{};
    uint32_t depthCurrent = 0;
    bool depthValid = false, previousDepthValid = false, depthWarned = false;

    AdapterViews& Views(GpuDevice& target) {
        auto it = std::find_if(adapters.begin(), adapters.end(), [&target](const AdapterViews& v) { return v.gpu == &target; });
        return it == adapters.end() ? adapters.emplace_back(target) : *it;
    }

    bool EnsureDepth(Size cells) {
        auto* device = gpu.Device();
        if (!depthSampler) {
            D3D11_SAMPLER_DESC sd{};
            sd.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
            sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
            sd.MaxAnisotropy = 1;
            sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
            if (FAILED(device->CreateSamplerState(&sd, &depthSampler))) return false;
        }
        if (!fitUav) {
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth = 48;
            bd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
            bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
            D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
            sd.Format = DXGI_FORMAT_R32_TYPELESS;
            sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
            sd.BufferEx.NumElements = bd.ByteWidth / 4;
            sd.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
            D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
            ud.Format = sd.Format;
            ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
            ud.Buffer.NumElements = sd.BufferEx.NumElements;
            ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
            if (FAILED(device->CreateBuffer(&bd, nullptr, fitData.ReleaseAndGetAddressOf())) ||
                FAILED(device->CreateShaderResourceView(fitData.Get(), &sd, fitSrv.ReleaseAndGetAddressOf())) ||
                FAILED(device->CreateUnorderedAccessView(fitData.Get(), &ud, fitUav.ReleaseAndGetAddressOf()))) return false;
        }
        return depth[0].Ensure(gpu, cells, 1, DXGI_FORMAT_R16G16B16A16_FLOAT) &&
               depth[1].Ensure(gpu, cells, 1, DXGI_FORMAT_R16G16B16A16_FLOAT);
    }

    bool EstimateDepth(bool history) {
        const auto& field = sample.field;
        if (!EnsureDepth(field.cells)) return false;
        const float inv = 1.0f / field.cellSizePx;
        struct Constants { Size frame, cells; float inv[2]; uint32_t flags, cut; };
        constexpr uint32_t kHistory = 64; // RELIEF_F_DEPTH_HISTORY
        const Constants c{RectSize(lastRect), field.cells, {inv, inv}, history ? kHistory : 0, field.sceneCutIndex};
        const auto next = depthCurrent ^ 1u;
        if (!depthFit.Run(gpu, g_cs_shared_depth_fit, sizeof(g_cs_shared_depth_fit), &c,
                          {field.flow, field.staticMask, field.stats}, {fitUav.Get()}, {1, 1}, 1, depthSampler.Get()) ||
            !depthFuse.Run(gpu, g_cs_shared_depth, sizeof(g_cs_shared_depth), &c,
                           {field.flow, fitSrv.Get(), history ? depth[depthCurrent].srv.Get() : nullptr, field.stats},
                           {depth[next].uav.Get()}, field.cells, 1, depthSampler.Get())) return false;
        depthCurrent = next;
        depthEpoch[next] = epoch;
        return true;
    }
};

SharedMotion::SharedMotion(GpuDevice& captureDevice) : impl_(std::make_unique<Impl>(captureDevice)) {}
SharedMotion::~SharedMotion() = default;

void SharedMotion::Reset() {
    auto& m = *impl_;
    if (m.estimator) m.estimator->Reset();
    m.sample = {};
    m.lastRect = {};
    m.lastTexture = {};
    m.lastQpc = 0;
    m.lastSequence = 0;
    m.depthValid = m.previousDepthValid = false;
}

void SharedMotion::ForgetDevice(GpuDevice* device) {
    impl_->adapters.remove_if([device](const AdapterViews& views) { return views.gpu == device; });
}

void SharedMotion::Push(const CapturedFrame& frame, const FrameGenSettings& settings, bool depth) {
    auto& m = *impl_;
    if (m.lastQpc && (frame.captureQpc <= m.lastQpc || QpcToMs(frame.captureQpc - m.lastQpc) > 250.0 ||
                      frame.contentRect != m.lastRect || frame.textureSize != m.lastTexture ||
                      (m.lastSequence && frame.sequence <= m.lastSequence))) Reset();
    ++m.epoch;
    m.lastQpc = frame.captureQpc;
    m.lastSequence = frame.sequence;
    m.lastRect = frame.contentRect;
    m.lastTexture = frame.textureSize;
    const auto previous = m.sample;
    const bool hadDepth = m.depthValid;
    m.depthValid = m.previousDepthValid = false;
    m.sample = {};
    if (m.creationFailed) return;
    if (!m.estimator) {
        std::wstring error;
        m.estimator = MotionEstimator::Create(m.gpu, error);
        if (!m.estimator) {
            m.creationFailed = true;
            MSR_LOG_WARN(L"Shared motion is unavailable: {}", error);
            return;
        }
    }
    m.estimator->SetSettings(settings);
    if (!m.estimator->PushFrame(frame.texture, frame.contentRect, frame.captureQpc)) {
        m.estimator->Reset();
        return;
    }
    m.sample = {m.estimator->PairInfo(), m.estimator->MotionField(), m.estimator->Acceleration()};
    if (depth && m.sample.field.valid) {
        const auto& field = m.sample.field;
        const bool history = hadDepth && previous.pair.currQpc == m.sample.pair.prevQpc &&
                             previous.field.cells == field.cells && previous.field.cellSizePx == field.cellSizePx;
        m.depthValid = m.EstimateDepth(history);
        m.previousDepthValid = m.depthValid && history;
        if (!m.depthValid && !m.depthWarned) {
            m.depthWarned = true;
            MSR_LOG_WARN(L"Shared depth estimation is unavailable; using motion without depth.");
        }
    }
}

Size SharedMotion::CaptureSize() const { return RectSize(impl_->lastRect); }

FramePairInfo SharedMotion::Pair() const { return impl_->sample.pair; }

ID3D11Texture2D* SharedMotion::NeuralGuide(float phase, float previousPhase, bool compatible) {
    auto& m = *impl_;
    auto* packed = compatible ? PackedField() : nullptr;
    auto* ctx = m.gpu.Context();
    if (!packed || m.packed.size.width < 2) {
        // Keep the transport extent across discontinuities. A zero metadata row disables motion
        // even when the texture still contains vectors from an earlier frame.
        if (m.neuralGuide.size.Empty() && !m.neuralGuide.Ensure(m.gpu, {2, 1}, 1)) return nullptr;
        const uint32_t y = m.neuralGuide.size.height - 1;
        const D3D11_BOX header{0, y, 0, 2, y + 1, 1};
        const float metadata[8]{};
        ctx->UpdateSubresource(m.neuralGuide.texture.Get(), 0, &header, metadata, sizeof(metadata), 0);
        m.neuralEpoch = 0;
        return m.neuralGuide.texture.Get();
    }
    if (m.neuralEpoch != m.epoch) {
        if (!m.neuralGuide.Ensure(m.gpu, m.packed.size, 1)) return nullptr;
        ctx->CopyResource(m.neuralGuide.texture.Get(), packed);
        m.neuralEpoch = m.epoch;
    }
    const uint32_t y = m.packed.size.height - 1;
    const D3D11_BOX header{1, y, 0, 2, y + 1, 1};
    const float phases[4]{phase, previousPhase, 0.0f, 0.0f};
    ctx->UpdateSubresource(m.neuralGuide.texture.Get(), 0, &header, phases, sizeof(phases), 0);
    return m.neuralGuide.texture.Get();
}

ID3D11Texture2D* SharedMotion::PackedField() {
    auto& m = *impl_;
    const auto& f = m.sample.field;
    if (!f.valid) return nullptr;
    if (m.packedEpoch != m.epoch) {
        const Size extent{f.cells.width, 2 * f.cells.height + 1};
        struct Constants { Size cells, frame; float cellSize; uint32_t cut; float padding[2]; };
        const Constants c{f.cells, CaptureSize(), f.cellSizePx, f.sceneCutIndex, {}};
        if (!m.packed.Ensure(m.gpu, extent, 1) ||
            !m.pack.Run(m.gpu, g_cs_motion_pack, sizeof(g_cs_motion_pack), &c, {f.flow, f.stats},
                        {m.packed.uav.Get(), nullptr}, extent, 1)) return nullptr;
        m.packedEpoch = m.epoch;
    }
    return m.packed.texture.Get();
}

MotionSample SharedMotion::ForStage(GpuDevice& gpu, Size contentSize, bool protectHud) {
    auto& m = *impl_;
    const Size sourceSize = CaptureSize();
    auto result = m.sample;
    if (!result.field.valid || contentSize.Empty()) return {};
    if (!protectHud) result.field.staticMask = nullptr;
    const bool remote = &gpu != &m.gpu;
    if (!remote && contentSize == sourceSize) return result;
    auto& views = m.Views(gpu);
    auto* input = result.field.flow;
    if (remote) {
        auto* packed = PackedField();
        if (!packed) return {};
        input = views.Upload(m.gpu, packed, m.epoch, AdapterViews::Flow);
    }
    if (!input) return {};
    if (result.field.staticMask && remote) {
        ComPtr<ID3D11Resource> resource;
        ComPtr<ID3D11Texture2D> mask;
        result.field.staticMask->GetResource(&resource);
        if (SUCCEEDED(resource.As(&mask))) result.field.staticMask = views.Upload(m.gpu, mask.Get(), m.epoch, AdapterViews::Mask);
        else result.field.staticMask = nullptr;
    }

    const float sx = static_cast<float>(contentSize.width) / sourceSize.width;
    const float sy = static_cast<float>(contentSize.height) / sourceSize.height;
    const float stride = std::max(sx, sy);
    const float cell = stride * result.field.cellSizePx;
    const Size cells = contentSize == sourceSize ? result.field.cells : Size{
        static_cast<uint32_t>(std::ceil(contentSize.width / cell)),
        static_cast<uint32_t>(std::ceil(contentSize.height / cell))};
    auto field = std::find_if(views.fields.begin(), views.fields.end(), [contentSize](const AdaptedField& f) {
        return f.content == contentSize;
    });
    if (field == views.fields.end()) {
        field = std::find_if(views.fields.begin(), views.fields.end(), [&m](const AdaptedField& f) { return f.epoch != m.epoch; });
        if (field == views.fields.end()) field = views.fields.emplace(views.fields.end());
    }
    if (field->epoch != m.epoch) {
        struct Constants { Size from, to; float scale[2], stride, padding; };
        const Constants c{result.field.cells, cells, {sx, sy}, stride, 0.0f};
        const auto* shader = remote ? g_cs_motion_adapt : g_cs_motion_adapt_local;
        const size_t shaderSize = remote ? sizeof(g_cs_motion_adapt) : sizeof(g_cs_motion_adapt_local);
        if (!field->flow.Ensure(gpu, cells, 2) || (remote && !field->EnsureStats(gpu.Device())) ||
            !views.adapt.Run(gpu, shader, shaderSize, &c, {input, nullptr},
                             {field->flow.uav.Get(), remote ? field->statsUav.Get() : nullptr}, cells, 2)) return {};
        field->content = contentSize;
        field->epoch = m.epoch;
    }
    result.field.flow = field->flow.srv.Get();
    if (remote) {
        result.field.stats = field->statsSrv.Get();
        result.field.sceneCutIndex = 0;
    }
    result.field.cells = cells;
    result.field.cellSizePx = cell;
    result.pair.meanMotionPx *= std::sqrt(sx * sy);
    return result;
}

MotionDepthView SharedMotion::DepthForStage(GpuDevice& gpu) {
    auto& m = *impl_;
    if (!m.depthValid) return {};
    const auto& current = m.depth[m.depthCurrent];
    const auto& previous = m.depth[m.depthCurrent ^ 1u];
    MotionDepthView v{current.srv.Get(), m.previousDepthValid ? previous.srv.Get() : nullptr};
    if (&gpu != &m.gpu) {
        auto& dst = m.Views(gpu);
        constexpr AdapterViews::Slot slots[]{AdapterViews::Depth0, AdapterViews::Depth1};
        const uint32_t index = m.depthCurrent;
        v.current = dst.Upload(m.gpu, current.texture.Get(), m.depthEpoch[index], slots[index]);
        if (v.current && v.previous)
            v.previous = dst.Upload(m.gpu, previous.texture.Get(), m.depthEpoch[index ^ 1u], slots[index ^ 1u]);
        else v.previous = nullptr;
    }
    SetCellUvScale(CaptureSize(), m.sample.field, v.uvScale);
    return v;
}

NeuralSurfaceGuide SharedMotion::SurfaceGuide(GpuDevice& gpu, int64_t captureQpc) {
    auto& m = *impl_;
    const auto& pair = m.sample.pair;
    if (pair.currQpc != captureQpc || !pair.valid) return {};

    NeuralSurfaceGuide guide;
    guide.skipHistory = pair.sceneCut;
    if (guide.skipHistory) return guide;

    const Size size = CaptureSize();
    // ForStage reuses the packed motion and cut flag on a separate NR
    // adapter. Only the current depth is needed here, even after a resize.
    const auto field = ForStage(gpu, size, false).field;
    if (!field.valid || !field.flow || !field.stats) return guide;
    guide.flow = field.flow;
    if (m.depthValid) {
        const auto& current = m.depth[m.depthCurrent];
        guide.depth = &gpu == &m.gpu ? current.srv.Get() :
            m.Views(gpu).Upload(m.gpu, current.texture.Get(), m.depthEpoch[m.depthCurrent],
                                m.depthCurrent ? AdapterViews::Depth1 : AdapterViews::Depth0);
    }
    guide.stats = field.stats;
    guide.cutIndex = field.sceneCutIndex;
    SetCellUvScale(size, field, guide.uvScale);
    guide.inverseFrame[0] = 1.0f / size.width;
    guide.inverseFrame[1] = 1.0f / size.height;
    return guide;
}

} // namespace moonsr
