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

#include "framegen/motion_estimator.h"

namespace moonsr {

enum class FrameGenDebugView : uint32_t { None = 0, Flow, Confidence, StaticMask };

// Motion analysis of one pair in a form that can cross devices. Any provider of motion may fill it (this generator's
// shaders on another GPU, or a hardware-accelerated or neural estimator); interpolation does not know where it came from.
//   field: RGBA32F, cells.width x (2 * cells.height + 1). Rows 0 .. h-1 = slice 0 and h .. 2h-1 = slice 1 of
//          MotionFieldView::flow (same units); texel (0, 2h).x > 0.5 = the pair is a scene cut.
//   mask:  R8 static-overlay mask at frame size, or null when HUD protection is off.
struct MotionPacket {
    ID3D11Texture2D* field = nullptr;
    ID3D11Texture2D* mask = nullptr;
};

class FrameGenerator : public MotionEstimator {
public:
    static std::unique_ptr<FrameGenerator> Create(GpuDevice& device, std::wstring& error, bool sharedMotion = false);
    ~FrameGenerator() override = default;

    // Synthesises the frame at phase t in (0,1) between RealFrame(1) (t = 0) and RealFrame(0) (t = 1) into `dst`,
    // a render target of exactly FrameSize(). On a scene cut it writes the nearer real frame instead of a blend.
    // Returns false if no valid pair exists or on a D3D failure. Leaves no RTV / SRV / UAV bound.
    // Optionally borrows the local phase's half-resolution RGBA16F selection (xy: motion in frame pixels,
    // z: newest-frame blend share, w: confidence). Use it before the next interpolation, push, or reset.
    // The selection is null on failure, in debug mode, or if the generator is on another device.
    virtual bool Interpolate(float t, ID3D11RenderTargetView* dst,
                             ID3D11ShaderResourceView** selection = nullptr) = 0;

    // Split operation: analysis on one device, interpolation on another (RemoteFrameGenerator). Exporter: PushFrame, then
    // ExportMotion; the textures stay owned by the generator and valid until the next PushFrame / Reset / SetSettings.
    // Importer: PushFrameOnly (history without analysis), then ImportMotion with textures of its own device; Interpolate
    // works only after it. Both sides need the same settings and frame sizes. False: not supported, or no valid pair.
    virtual bool ExportMotion(MotionPacket&) { return false; }
    virtual bool PushFrameOnly(ID3D11Texture2D*, const RectI&, int64_t) { return false; }
    virtual bool ImportMotion(const MotionPacket&) { return false; }

    // Diagnostic output instead of the interpolated colour (for tools and tuning).
    virtual void SetDebugView(FrameGenDebugView view) = 0;
    virtual bool LosslessFallback() const { return false; }
};

} // namespace moonsr
