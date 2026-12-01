// Sub-block refinement of the motion field on the GPU's matrix hardware (Vulkan VK_KHR_cooperative_matrix on the same
// adapter as the Direct3D 11 device). Same method as fg_refine_shared_cs.hlsl, see shaders/framegen/fg_refine_matrix.comp.
// Optional: Create returns null when the build has no Vulkan headers, or the system no Vulkan driver, or the GPU no usable
// matrix type (decided by the reported properties, never by vendor). vulkan-1.dll is loaded at run time.
//
// One round trip per pair: D3D11 signals fence A -> Vulkan waits for A, runs the shader, signals fence B -> D3D11 waits for B.
// Two fences, because D3D11 cannot signal a fence whose later value is already queued by somebody else.
//
// D3D11 never waits for a value that is not queued on the Vulkan side, and a watchdog (thread-pool timer) releases it from
// the CPU when queued work does not finish within 500 ms. After any failure the instance is unusable (Healthy() is false)
// and the caller goes back to its shader.
//
// Threading: one thread only (the owner of the D3D11 immediate context). The watchdog touches only the fences (free-threaded).
#pragma once

#include "gpu/gpu_device.h"

#include <atomic>
#include <memory>
#include <string>

namespace moonsr {

// Everything the pass reads and writes, created with D3D11_RESOURCE_MISC_SHARED | SHARED_NTHANDLE on the device of Create.
struct MatrixRefineTextures {
    ID3D11Texture2D* luma[2] = {}; // R16F, one per history slot
    ID3D11Texture2D* parent = nullptr; // RGBA32F array of two
    ID3D11Texture2D* hud = nullptr;    // R8
    ID3D11Texture2D* out = nullptr;    // RGBA32F array of two
};

class MatrixRefine {
public:
    static std::unique_ptr<MatrixRefine> Create(GpuDevice& device, std::wstring& error);
    virtual ~MatrixRefine() = default;

    // Imports the textures (their contents become undefined) and prepares the pass. `constants` = FgConstants of the pass
    // (96 bytes), `tier` its gU0.z (1 or 2). Replaces what was attached.
    virtual bool Attach(const MatrixRefineTextures& textures, const void* constants, uint32_t tier, Size cells, std::wstring& error) = 0;
    virtual void Detach() = 0;

    // Queues the pass for the pair whose newest frame is in slot `current`. False: nothing was queued that D3D11 waits for.
    virtual bool Run(uint32_t current, std::wstring& error) = 0;

    virtual bool Healthy() const = 0;
};

// For tests only. Read when an instance is created (validation) or at the named call (fault). Nothing in the product sets it.
struct MatrixRefineTestHooks {
    enum Fault : int {
        None = 0,
        Create,
        Attach,
        Signal,     // the D3D11 side cannot signal
        Submit,     // the Vulkan queue rejects the work
        NeverSignal, // the work runs, but its fence is never signalled
        NeverStart, // the work waits for a fence value that never comes
    };
    std::atomic<int> fault{None};
    std::atomic<bool> validation{false}; // validation layer incl. synchronisation checks; messages are counted and printed
    std::atomic<int> messages{0};
    std::atomic<int> instances{0}; // alive, including any that had to be leaked
    std::atomic<uint64_t> runs{0}; // pairs queued on the Vulkan side
    std::atomic<int> forceDims{0}; // M * 100 + N, 0 = the device's best
    std::atomic<bool> forceHalfResult{false};
};
MatrixRefineTestHooks& MatrixRefineHooks();

} // namespace moonsr
