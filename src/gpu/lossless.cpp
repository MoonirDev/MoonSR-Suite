#include "gpu/lossless.h"
#include "core/log.h"
#include <atomic>

namespace moonsr::ls {
namespace {
std::atomic_bool enabled{false};
const Api* Bridge() {
    static const Api* api = []() -> const Api* {
        wchar_t file[MAX_PATH];
        const DWORD length = GetModuleFileNameW(nullptr, file, MAX_PATH);
        if (!length || length >= MAX_PATH) return nullptr;
        std::wstring path(file, length);
        path.resize(path.find_last_of(L'\\') + 1);
        // Only load MoonSR's own bridge beside the application. Lossless.dll is data.
        HMODULE module = LoadLibraryExW((path + L"MoonSR_Lossless.dll").c_str(), nullptr,
                                       LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) return nullptr;
        auto get = reinterpret_cast<GetApi>(GetProcAddress(module, "MoonLossless"));
        return get ? get(abi) : nullptr;
    }();
    return api;
}
}

void SetEnabled(bool value) { enabled = value; }

bool Available(Model model) {
    return enabled && model != None && unsigned(model) < 32 && Bridge() && (Bridge()->available() & (1u << model));
}

void Effect::Reset() {
    if (state_) Bridge()->destroy(state_);
    state_ = nullptr;
    config_ = {};
}

void Effect::InvalidateHistory() {
    if (state_) Bridge()->invalidateHistory(state_);
}

ID3D11ShaderResourceView* Effect::Run(ID3D11Device* device, Config config, ID3D11ShaderResourceView* src,
                                      ID3D11ShaderResourceView* previous, float phase, bool newPair) {
    if (!enabled) return nullptr;
    if (config_ != config) {
        Reset();
        config_ = config;
        if (Available(config.model)) state_ = Bridge()->create(device, &config_);
        if (!state_) MSR_LOG_WARN(L"Lossless Scaling model {} unavailable for {}x{}", unsigned(config.model),
                                  config.input.width, config.input.height);
    }
    return state_ ? Bridge()->render(state_, src, previous, phase, newPair) : nullptr;
}
} // namespace moonsr::ls
