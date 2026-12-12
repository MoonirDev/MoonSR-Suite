#pragma once

#include "core/types.h"

#include <algorithm>
#include <array>
#include <vector>

namespace moonsr {

// These values are stored in settings.ini and shared with the pixel shader.
enum class ScreenShaderPreset : uint32_t {
    Off = 0,
    CrtMonitor = 1,
    CrtTv = 2,
    HandheldLcd = 3,
    DotMatrix = 4,
    Scanlines = 5,
    PocketLcd = 6,
    Vibrance = 7,
    Vignette = 8,
    AdaptiveSharpen = 9,
};

struct ScreenShaderSettings {
    static constexpr uint32_t kMaxGridSize = 8192;

    ScreenShaderPreset preset = ScreenShaderPreset::Off;
    int pattern = 0;      // pattern or post-processing strength, percent
    int beam = 0;         // CRT beam softness, percent
    int mask = 0;         // CRT phosphor or LCD stripe strength, percent
    int brightness = 100;
    bool bgr = false;
    Size manualGrid;      // empty = use the capture dimensions
    int curvature = 0;   // CRT screen curvature, percent

    bool operator==(const ScreenShaderSettings&) const = default;
};

constexpr ScreenShaderPreset ScreenShaderPresetFromId(long long id) {
    return id >= 0 && id <= static_cast<long long>(ScreenShaderPreset::AdaptiveSharpen)
        ? static_cast<ScreenShaderPreset>(id) : ScreenShaderPreset::Off;
}

constexpr ScreenShaderSettings ScreenShaderDefaults(ScreenShaderPreset preset) {
    switch (preset) {
    case ScreenShaderPreset::CrtMonitor:  return {preset, 58, 18, 24, 104, false, {}};
    case ScreenShaderPreset::CrtTv:       return {preset, 52, 63, 19, 106, false, {}};
    case ScreenShaderPreset::HandheldLcd: return {preset, 46,  0, 15, 104, false, {}};
    case ScreenShaderPreset::DotMatrix:   return {preset, 60,  0,  0, 100, false, {}};
    case ScreenShaderPreset::Scanlines:  return {preset, 38,  0,  0, 100, false, {}};
    case ScreenShaderPreset::PocketLcd:   return {preset, 52,  0,  0, 100, false, {}};
    case ScreenShaderPreset::Vibrance:    return {preset, 45,  0,  0, 100, false, {}};
    case ScreenShaderPreset::Vignette:    return {preset, 38,  0,  0, 100, false, {}};
    case ScreenShaderPreset::AdaptiveSharpen: return {preset, 45, 0, 0, 100, false, {}};
    case ScreenShaderPreset::Off:        return {};
    }
    return {};
}

inline ScreenShaderSettings NormalizeScreenShader(ScreenShaderSettings settings) {
    settings.preset = ScreenShaderPresetFromId(static_cast<uint32_t>(settings.preset));
    settings.pattern = std::clamp(settings.pattern, 0, 100);
    settings.beam = std::clamp(settings.beam, 0, 100);
    settings.mask = std::clamp(settings.mask, 0, 100);
    settings.brightness = std::clamp(settings.brightness, 50, 150);
    settings.curvature = std::clamp(settings.curvature, 0, 100);
    if (settings.manualGrid.Empty() || settings.manualGrid.width > ScreenShaderSettings::kMaxGridSize ||
        settings.manualGrid.height > ScreenShaderSettings::kMaxGridSize)
        settings.manualGrid = {};
    return settings;
}

using ScreenShaderStack = std::vector<ScreenShaderSettings>;
inline constexpr size_t kMaxScreenShaders = static_cast<size_t>(ScreenShaderPreset::AdaptiveSharpen);

inline ScreenShaderStack NormalizeScreenShaderStack(const ScreenShaderStack& stack) {
    ScreenShaderStack result;
    result.reserve(std::min(stack.size(), kMaxScreenShaders));
    std::array<bool, kMaxScreenShaders + 1> seen{};
    for (const auto& entry : stack) {
        const auto shader = NormalizeScreenShader(entry);
        const auto id = static_cast<size_t>(shader.preset);
        if (id == 0 || seen[id]) continue;
        seen[id] = true;
        result.push_back(shader);
    }
    return result;
}

} // namespace moonsr
