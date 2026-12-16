#pragma once

#include "framegen/motion_estimator.h"

namespace moonsr {

struct CapturedFrame;
struct NeuralSurfaceGuide;

// Owns the capture-domain analysis and materializes device-local views for the pending real pair.
class SharedMotion {
public:
    explicit SharedMotion(GpuDevice& captureDevice);
    ~SharedMotion();

    void Push(const CapturedFrame& frame, const FrameGenSettings& settings, bool depth);
    void Reset();
    void ForgetDevice(GpuDevice* device);
    Size CaptureSize() const;
    MotionSample ForStage(GpuDevice& device, Size contentSize, bool protectHud);
    MotionDepthView DepthForStage(GpuDevice& device);
    NeuralSurfaceGuide SurfaceGuide(GpuDevice& device, int64_t captureQpc);
    ID3D11Texture2D* NeuralGuide(float phase, float previousPhase, bool compatible);

    FramePairInfo Pair() const;

private:
    ID3D11Texture2D* PackedField();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace moonsr
