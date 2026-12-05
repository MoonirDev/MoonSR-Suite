// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "gpu.h"
#include <algorithm>

namespace neural {
enum class Encoding : uint32_t { Sdr709, ScRgb };
inline unsigned WorkingExtent(unsigned fullExtent, unsigned selectedPercent, unsigned superlitePercent) {
    // Combine both percentages before rounding to whole pixels.
    return std::max(1u, fullExtent * selectedPercent * superlitePercent / 10000);
}
struct CompositionSettings {
    float detail = 1.f;
    float colour = 1.f;
    float maxRatio = 2.f;
    float whiteNits = 203.f;     // scRGB unit = 80 nits; SDR bypasses this bridge
    uint32_t reversible = 0;     // upstream: knee, Neutwo composed/replace, hybrid composed/replace
    uint32_t reconstruction = 1; // upstream matched residual, same frame only
    bool apply = true;
    bool superlite = false;
};
// The pinned OptiScaler cbuffer layout, with a MoonSR flag in the final padding slot.
struct CompositionConstants {
    uint32_t mode = 0;
    float whitePoint = 1;
    uint32_t width = 0, height = 0;
    float detail = 1, colour = 1;
    uint32_t debugView = 0;
    float maxRatio = 2;
    uint32_t passthrough = 1;
    float mvScaleX = 1, mvScaleY = 1;
    uint32_t guideWidth = 0, guideHeight = 0, compareMode = 0;
    float compareSplit = .5f, compareZoom = 1;
    uint32_t compareSwap = 0, transfer = 1;
    float debugScale = 1;
    uint32_t reversible = 0, applyModel = 1, useGameExposure = 0;
    float exposurePreMul = 1;
    uint32_t skipKeep = 0;
};
static_assert(sizeof(CompositionConstants) == 96);

class Composition {
  public:
    void Initialize(ID3D12Device *);
    void Encode(Gpu &, Recording &, Resource &original, Resource &proxy, Encoding, const CompositionSettings &,
                Resource *keep = nullptr);
    void Downsample(Gpu &, Recording &, Resource &fullProxy, Resource &workingProxy, bool superlite);
    void MeasurePassTone(Gpu &, Recording &, Resource &workingProxy, Resource &model, Resource &passTone,
                         Resource *firstPassTone = nullptr);
    void Resolve(Gpu &, Recording &, Resource &workingProxy, Resource &model, Resource &original, Resource &output,
                 Encoding, const CompositionSettings &, Resource *previousOriginal, Resource *previousModel,
                 Resource *passTone);

  private:
    Kernel kernel_;
    CompositionConstants Constants(uint32_t width, uint32_t height, Encoding, const CompositionSettings &) const;
};
} // namespace neural
