// Frame generation module contract. Header owned by the lead. Implementation: frame-generation-engineer.
//
// FrameGenerator keeps a short history of REAL frames at game resolution, estimates motion between the two most
// recent ones once per pair, and synthesises intermediate frames at arbitrary phases from that ORIGINAL pair.
// A generated frame is never used as an interpolation source.
//
// Cost structure (deliberate): PushFrame does the heavy work once per real frame (copy, pyramid, bidirectional
// optical flow, confidence, scene-cut and static-region analysis). Interpolate is the light per-generated-frame
// work (warp both frames to phase t, blend by confidence, fallbacks). This is what makes 3X-6X affordable.
//
// Everything works at the game's resolution; upscaling real and generated frames happens afterwards (ScalePass).
//
// Threading: one thread only (the thread that owns the GpuDevice immediate context).
#pragma once

#include "core/types.h"
#include "gpu/gpu_device.h"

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

enum class FrameGenDebugView : uint32_t { None = 0, Flow, Confidence, StaticMask };

// Read-only view of the motion analysis of the newest pair, for other GPU stages (temporal upscaling).
// The generator is also the project's motion estimator: one analysis per real frame serves both frame generation
// and temporal reconstruction. All resources stay owned by the generator and are valid until the next PushFrame /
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

// Motion analysis of one pair in a form that can cross devices. Any provider of motion may fill it (this generator's
// shaders on another GPU, or a hardware-accelerated or neural estimator); interpolation does not know where it came from.
//   field: RGBA32F, cells.width x (2 * cells.height + 1). Rows 0 .. h-1 = slice 0 and h .. 2h-1 = slice 1 of
//          MotionFieldView::flow (same units); texel (0, 2h).x > 0.5 = the pair is a scene cut.
//   mask:  R8 static-overlay mask at frame size, or null when HUD protection is off.
struct MotionPacket {
    ID3D11Texture2D* field = nullptr;
    ID3D11Texture2D* mask = nullptr;
};

class FrameGenerator {
public:
    static std::unique_ptr<FrameGenerator> Create(GpuDevice& device, std::wstring& error);
    virtual ~FrameGenerator() = default;

    virtual void SetSettings(const FrameGenSettings& settings) = 0;

    // Copies `srcRect` of `src` into the history as the newest real frame (the caller may release `src`
    // afterwards) and analyses the (previous, newest) pair. A size change resets the history.
    // `qpc` is the frame's capture time. Returns false on a D3D failure (see log).
    virtual bool PushFrame(ID3D11Texture2D* src, const RectI& srcRect, int64_t qpc) = 0;

    // Drops all history (e.g. after a pipeline reset).
    virtual void Reset() = 0;

    virtual FramePairInfo PairInfo() const = 0;

    // What really ran the analysis of the newest pair: None before the first one, after Reset and whenever shaders did it.
    virtual FrameGenAcceleration Acceleration() const { return FrameGenAcceleration::None; }

    // History access: index 0 = newest real frame, 1 = the one before. Null if not available.
    // Textures are BGRA8 UNORM at frame size, shader-resource bindable, whole texture valid.
    virtual ID3D11Texture2D* RealFrame(uint32_t index) const = 0;
    virtual Size FrameSize() const = 0;

    // Synthesises the frame at phase t in (0,1) between RealFrame(1) (t = 0) and RealFrame(0) (t = 1) into `dst`,
    // a render target of exactly FrameSize(). On a scene cut it writes the nearer real frame instead of a blend.
    // Returns false if no valid pair exists or on a D3D failure. Leaves no RTV / SRV / UAV bound.
    // Optionally borrows the local phase's half-resolution RGBA16F selection (xy: motion in frame pixels,
    // z: newest-frame blend share, w: confidence). Use it before the next interpolation, push, or reset.
    // The selection is null on failure, in debug mode, or if the generator is on another device.
    virtual bool Interpolate(float t, ID3D11RenderTargetView* dst,
                             ID3D11ShaderResourceView** selection = nullptr) = 0;

    // Motion analysis of the newest pair for other GPU stages. See MotionFieldView.
    virtual MotionFieldView MotionField() const = 0;

    // Split operation: analysis on one device, interpolation on another (RemoteFrameGenerator). Exporter: PushFrame, then
    // ExportMotion; the textures stay owned by the generator and valid until the next PushFrame / Reset / SetSettings.
    // Importer: PushFrameOnly (history without analysis), then ImportMotion with textures of its own device; Interpolate
    // works only after it. Both sides need the same settings and frame sizes. False: not supported, or no valid pair.
    virtual bool ExportMotion(MotionPacket&) { return false; }
    virtual bool PushFrameOnly(ID3D11Texture2D*, const RectI&, int64_t) { return false; }
    virtual bool ImportMotion(const MotionPacket&) { return false; }

    // Diagnostic output instead of the interpolated colour (for tools and tuning).
    virtual void SetDebugView(FrameGenDebugView view) = 0;
};

} // namespace moonsr
