// GPU motion analysis of consecutive real frames, used by temporal filters and frame generation.
#pragma once

#include "core/types.h"
#include "gpu/gpu_device.h"
#include "gpu/lossless.h"

#include <memory>
#include <string>

namespace moonsr {

enum class FrameGenQuality : uint32_t {
    Performance = 0, // integrated / old GPUs: coarsest flow, cheapest warp
    Balanced,
    Quality,
};

// Matrix hardware that ran the motion analysis of the newest pair (the name each vendor uses for it).
enum class FrameGenAcceleration : uint32_t {
    None = 0, // ordinary shader units only
    TensorCore, // NVIDIA
    MatrixCore, // AMD
    XmxCore, // Intel
};

// The kind a GPU of this vendor has, if it has any. A backend reports this for the device it runs on (the GPU chosen for
// frame generation, not the main one). Other vendors: None, so nothing is ever claimed for them.
constexpr FrameGenAcceleration MatrixHardwareOf(Vendor vendor) {
    switch (vendor) {
    case Vendor::Nvidia: return FrameGenAcceleration::TensorCore;
    case Vendor::Amd: return FrameGenAcceleration::MatrixCore;
    case Vendor::Intel: return FrameGenAcceleration::XmxCore;
    default: return FrameGenAcceleration::None;
    }
}

// Text of the status bar; null = no bar.
constexpr const wchar_t* AccelerationBarText(FrameGenAcceleration a) {
    switch (a) {
    case FrameGenAcceleration::TensorCore: return L"Tensor core hardware acceleration active";
    case FrameGenAcceleration::MatrixCore: return L"Matrix core hardware acceleration active";
    case FrameGenAcceleration::XmxCore: return L"XMX core hardware acceleration active";
    default: return nullptr;
    }
}

struct FrameGenSettings {
    FrameGenQuality quality = FrameGenQuality::Performance;
    float flowScale = 0.5f;      // resolution of motion estimation relative to the frame, 0.25 .. 1.0
    bool hudProtection = true;   // keep static overlay regions (HUD, text) from being warped
    bool preciseMotion = false;  // refine subpixel motion for higher frame-generation multipliers
    // Above 50% flow scale, Performance: no finest-level search, refinement with nine candidates and one sub-pixel step
    // instead. Set by RemoteFrameGenerator only: a local generator's field also feeds MoonSR v2, anti-aliasing and
    // parallax, which must not change with it.
    bool fastSearch = false;
    // Run part of the motion analysis on the GPU's matrix hardware when it has any and that works; shaders otherwise.
    bool hardwareAcceleration = false;
    ls::Model model = ls::None;  // Only the generator consumes this, never the shared motion estimator.
    bool operator==(const FrameGenSettings&) const = default;
};

// Result of analysing the newest pair, available after PushFrame.
struct FramePairInfo {
    bool valid = false;        // two frames of equal size are available and flow was computed
    bool statsValid = false;   // the readback fields below belong to a completed pair (not the zero default)
    bool sceneCut = false;     // the pair is unrelated (cut / teleport); Interpolate must not blend across it
    float meanConfidence = 0;  // 0..1, average flow confidence over the frame (may lag by one pair if read back async)
    float meanMotionPx = 0;    // average motion magnitude in frame pixels (same remark)
    float texturedFraction = 0; // 0..1, cells whose source std dev exceeds the textured threshold (same remark)
    int64_t prevQpc = 0;
    int64_t currQpc = 0;
};

// Read-only view of the motion analysis of the newest pair, for other GPU stages (temporal upscaling).
// The estimator owns the resources. They are valid until the next PushFrame /
// Reset / SetSettings; bind them as shader resources only.
struct MotionFieldView {
    bool valid = false; // false until two frames of equal size have been analysed
    // Texture2DArray, RGBA32F, one texel per motion cell. Slice 0: motion of content from the previous frame to the
    // newest (prev -> curr). Slice 1: newest to previous (curr -> prev). xy = displacement in FRAME pixels,
    // z = confidence 0..1 (forward-backward consistency x match quality), w = normalised match residual
    // (rms / (stddev + 2)).
    ID3D11ShaderResourceView* flow = nullptr;
    Size cells;              // motion-field resolution
    // Frame pixels per cell (cell size / flow scale). The grid is rounded up, so cells.width * cellSizePx can
    // exceed the frame width by less than one cell.
    float cellSizePx = 0.0f;
    // Full-resolution R8 mask of static overlays (HUD); may be null when HUD protection is off.
    ID3D11ShaderResourceView* staticMask = nullptr;
    // Buffer<uint> whose element `sceneCutIndex` is non-zero when the newest pair is a scene cut. Readable in a
    // shader in the same frame (no CPU readback involved). May be null if unavailable; a consumer then has no
    // scene-cut signal.
    ID3D11ShaderResourceView* stats = nullptr;
    uint32_t sceneCutIndex = 0;
};

// Pair metadata and device-local views, in the pixel coordinates of a consumer's content rectangle.
struct MotionSample {
    FramePairInfo pair;
    MotionFieldView field;
    FrameGenAcceleration acceleration = FrameGenAcceleration::None;
};

// Capture-grid signed relative inverse depth, confidence, independent motion, and near-surface weight.
// The depth is scene-local and can be unknown (zero confidence). Views sample normalized content UVs
// after multiplying by uvScale to account for the partial final cell.
struct MotionDepthView {
    ID3D11ShaderResourceView* current = nullptr;
    ID3D11ShaderResourceView* previous = nullptr;
    float uvScale[2]{};
};

// Use from the thread that owns the device's immediate context.
class MotionEstimator {
public:
    // GPU-only consumers may omit CPU statistics readback. The GPU field and cut flag are still produced.
    static std::unique_ptr<MotionEstimator> Create(GpuDevice& device, std::wstring& error, bool readbackStats = true);
    static std::unique_ptr<MotionEstimator> CreateFrameHistory(GpuDevice& device, std::wstring& error);
    virtual ~MotionEstimator() = default;

    virtual void SetSettings(const FrameGenSettings& settings) = 0;

    // Copies `srcRect` of `src` into the history as the newest real frame (the caller may release `src`
    // afterwards) and analyses the (previous, newest) pair. A size change resets the history.
    // `qpc` is the frame's capture time. Returns false on a D3D failure (see log).
    virtual bool PushFrame(ID3D11Texture2D* src, const RectI& srcRect, int64_t qpc) = 0;

    virtual bool PushFrameWithMotion(ID3D11Texture2D*, const RectI&, int64_t, const MotionSample&) { return false; }
    virtual ID3D11ShaderResourceView* RealFrameSrv(uint32_t) const { return nullptr; }

    // Drops all history (e.g. after a pipeline reset).
    virtual void Reset() = 0;

    virtual FramePairInfo PairInfo() const = 0;

    // What really ran the analysis of the newest pair: None before the first one, after Reset and whenever shaders did it.
    virtual FrameGenAcceleration Acceleration() const { return FrameGenAcceleration::None; }

    // History access: index 0 = newest real frame, 1 = the one before. Null if not available.
    // Textures are BGRA8 UNORM at frame size, shader-resource bindable, whole texture valid.
    virtual ID3D11Texture2D* RealFrame(uint32_t index) const = 0;
    virtual Size FrameSize() const = 0;

    virtual MotionFieldView MotionField() const = 0;
};

} // namespace moonsr
