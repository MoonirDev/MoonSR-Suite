// SPDX-License-Identifier: GPL-3.0-only
#include "framegen.h"
#include "legacy.h"
#include "scale.h"

namespace lossless {
unsigned Available() noexcept {
    try { return Installed().available; }
    catch (...) { return 0; }
}

void* Create(ID3D11Device* device, const Config* config) noexcept {
    if (!device || !config || config->model >= 32 || !(Available() & (1u << config->model)) ||
        config->input.Empty() || config->output.Empty()) return nullptr;
    try {
        Config c = *config;
        if (c.model < LS1) {
            if (c.input != c.output) return nullptr;
            const auto shortest = std::min(c.input.width, c.input.height);
            c.flow = std::clamp(c.flow, std::min(1.f, 128.f / shortest), 1.f);
        }
        switch (c.model) {
        case FG4: return new Fourth(device, c);
        case FG3: case FG3Fast: return new Third(device, c);
        case FG2: case FG2Fast: case FG1: return new Legacy(device, c);
        default: return new Scale(device, c);
        }
    } catch (...) { return nullptr; }
}

void Destroy(void* handle) noexcept { delete static_cast<Compute*>(handle); }
void InvalidateHistory(void* handle) noexcept { static_cast<Compute*>(handle)->seeded = false; }

SRV* Render(void* handle, SRV* src, SRV* prev, float t, bool pair) noexcept {
    auto& pass = *static_cast<Compute*>(handle);
    pass.now = src;
    pass.old = prev;
    try {
        pass.Render(t, pair);
        pass.Finish();
        return pass.result.srv.Get();
    } catch (...) {
        pass.Finish();
        return nullptr;
    }
}
} // namespace lossless

extern "C" __declspec(dllexport) const moonsr::ls::Api* MoonLossless(unsigned version) {
    using namespace lossless;
    static const Api api{Available, Create, Destroy, InvalidateHistory, Render};
    return version == abi ? &api : nullptr;
}
