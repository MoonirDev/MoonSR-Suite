// What a registered feature of the performance test sees (cost_benchmark.h). Internal to src/engine.
// Threading: everything here runs on the test thread.
#pragma once

#include "engine/cost_benchmark.h"
#include "gpu/gpu_device.h"

#include <wrl/client.h>

#include <functional>
#include <string>
#include <vector>

namespace moonsr {

struct CostTiming {
    double ms = 0.0, p95Ms = 0.0;
    uint32_t samples = 0;
    explicit operator bool() const { return samples > 0; }
};

class CostRun {
public:
    virtual ~CostRun() = default;

    virtual GpuDevice& Device() = 0;           // the GPU under test
    virtual GpuDevice* MainDevice() = 0;       // the other GPU that shows the picture; null = same GPU
    virtual const CostRequest& Request() const = 0;
    virtual bool Cancelled() const = 0;        // ends the run when true; also when the time limit is reached

    // The test picture: `index` counts up, the content moves back and forth. NextFrame is on Device(), MainFrame on
    // MainDevice(), both at Request().from (BGRA8). Scaled is the picture at Request().to.
    virtual ID3D11Texture2D* Frame(uint64_t index) = 0;
    virtual ID3D11Texture2D* MainFrame(uint64_t index) = 0;
    virtual ID3D11ShaderResourceView* Scaled(uint64_t index) = 0;
    virtual RectI FrameRect() const = 0;
    virtual RectI Content() const = 0;         // where the picture lies in the output (Fit)
    // A BGRA8 render target of the given size on the device under test (or on the main GPU). Kept for the whole run.
    virtual ID3D11RenderTargetView* Target(Size size, bool onMain = false) = 0;

    // GPU time of each section, measured together in this order: warm-up, then back-to-back iterations. An empty
    // result means cancelled or failed; Fail() has the reason then.
    virtual std::vector<CostTiming> Time(const std::vector<std::function<bool()>>& sections) = 0;
    // Time per step when steps are submitted back to back with two in flight (other GPUs and other processes included).
    // `waitOn`: the device whose queue tells when a step is complete.
    virtual CostTiming Sustained(GpuDevice& waitOn, const std::function<bool()>& step) = 0;
    virtual const std::wstring& Fail() const = 0;

    virtual void Add(const std::wstring& name, const CostTiming& timing, const std::wstring& info = {},
                     double perDisplayedFrame = 1.0, double framesPerSecond = 0.0) = 0;
    virtual void AddReason(const std::wstring& name, const std::wstring& reason) = 0;
    virtual void Summary(const std::wstring& sentence) = 0;
};

struct CostFeature {
    CostFeatureInfo info;
    // Why it cannot run (plain words); empty = run it. Must be cheap: no device creation.
    std::function<std::wstring(const CostRequest&, const AdapterInfo&)> unavailable;
    std::function<void(CostRun&)> run;
};

const std::vector<CostFeature>& CostFeatureRegistry();

} // namespace moonsr
